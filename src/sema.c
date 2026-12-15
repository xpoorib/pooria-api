#include "sema.h"

/* ================= internal structures ================================ */

typedef struct Binding {
  char *name;
  int slot;
  int is_global;
  int is_fix;
  SymKind kind;          /* SYM_VALUE / SYM_FUNCTION / SYM_TYPE / SYM_MODULE */
  ModuleInfo *mod;       /* SYM_MODULE */
  RecordDef *rec;        /* SYM_TYPE */
  Type *ty;
  FuncSig *sig;          /* SYM_FUNCTION */
  int captured;          /* boxed into a cell */
  int func_depth;        /* 0 = module top */
  int param_idx;         /* >=0 if parameter */
  Node *decl;
  /* Identifier nodes referring to this binding in its own frame, recorded
   * so that is_cell can be stamped on all of them when a nested closure
   * captures the binding (even if the capture appears later in the source). */
  Node **refs;
  int n_refs, cap_refs;
} Binding;

static void binding_add_ref(Binding *b, Node *n) {
  if (b->n_refs == b->cap_refs) {
    b->cap_refs = b->cap_refs ? b->cap_refs * 2 : 4;
    b->refs = por_realloc(b->refs, sizeof(Node *) * (size_t)b->cap_refs);
  }
  b->refs[b->n_refs++] = n;
}

/* Mark a binding as captured and fix up every recorded reference. */
static void binding_capture(Binding *b) {
  b->captured = 1;
  if (b->decl) b->decl->captured = 1;
  for (int i = 0; i < b->n_refs; i++)
    if (b->refs[i]->res == RES_LOCAL && b->refs[i]->slot == b->slot)
      b->refs[i]->is_cell = 1;
}

typedef struct {
  Binding *binds;
  int n, cap;
  int is_module;
} Scope;

typedef struct {
  Node *node;            /* FUNCDECL / FUNCEXPR / NULL for module top */
  FuncInfo *fi;
  int func_depth;
  int next_slot;
  Type *ret;
  int loop_depth;
  int try_depth;
} FuncCtx;

typedef struct {
  SemaEnv *env;
  ModuleInfo *mod;
  const char *from_dir;
  Scope **scopes;
  int n_scopes, cap_scopes;
  FuncCtx **fstack;
  int n_fstack, cap_fstack;
  Vec used_mods;         /* ModuleInfo* imported by this module */
  int next_global;
  int failed;            /* error count at entry */
  int expr_depth;        /* sema_expr recursion guard (long + chains) */
  int depth_reported;    /* report the nesting-limit error only once */
} Sema;

static void sema_block(Sema *s, Node *blk);
void sema_function(Sema *s, Node *n);

static void serr(Sema *s, Node *n, const char *fmt, ...) {
  if (!fmt) fmt = "";
  va_list ap;
  va_start(ap, fmt);
  va_list ap2;
  va_copy(ap2, ap);
  int m = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  char *msg = por_alloc((size_t)m + 1);
  vsnprintf(msg, (size_t)m + 1, fmt, ap2);
  va_end(ap2);
  diags_add(s->env->errs, n && n->file ? n->file : s->mod->name,
            n ? n->line : 0, n ? n->col : 0, "%s", msg);
  free(msg);
}

static Arena *A(Sema *s) { return s->env->a; }

/* ================= scopes ============================================= */

static void push_scope(Sema *s, int is_module) {
  if (s->n_scopes == s->cap_scopes) {
    s->cap_scopes = s->cap_scopes ? s->cap_scopes * 2 : 8;
    s->scopes = por_realloc(s->scopes, sizeof(Scope *) * (size_t)s->cap_scopes);
  }
  Scope *sc = arena_alloc(A(s), sizeof(Scope));
  sc->is_module = is_module;
  s->scopes[s->n_scopes++] = sc;
}

static void pop_scope(Sema *s) {
  Scope *sc = s->scopes[--s->n_scopes];
  for (int i = 0; i < sc->n; i++) free(sc->binds[i].refs);
  free(sc->binds); /* Binding structs live in the arena; the array is malloc'd */
  sc->binds = NULL;
  sc->n = sc->cap = 0;
}

static Binding *scope_find(Sema *s, const char *name) {
  for (int i = s->n_scopes - 1; i >= 0; i--) {
    Scope *sc = s->scopes[i];
    for (int j = sc->n - 1; j >= 0; j--)
      if (strcmp(sc->binds[j].name, name) == 0) return &sc->binds[j];
  }
  return NULL;
}

static Binding *bind_add(Sema *s, const char *name) {
  Scope *sc = s->scopes[s->n_scopes - 1];
  if (sc->n == sc->cap) {
    sc->cap = sc->cap ? sc->cap * 2 : 8;
    sc->binds = por_realloc(sc->binds, sizeof(Binding) * (size_t)sc->cap);
  }
  Binding *b = &sc->binds[sc->n++];
  memset(b, 0, sizeof *b);
  b->name = arena_strdup(A(s), name);
  return b;
}

static FuncCtx *fc_top(Sema *s) { return s->fstack[s->n_fstack - 1]; }

static void push_fctx(Sema *s, Node *node, FuncInfo *fi, Type *ret, int arity) {
  if (s->n_fstack == s->cap_fstack) {
    s->cap_fstack = s->cap_fstack ? s->cap_fstack * 2 : 8;
    s->fstack = por_realloc(s->fstack, sizeof(FuncCtx *) * (size_t)s->cap_fstack);
  }
  FuncCtx *fc = arena_alloc(A(s), sizeof(FuncCtx));
  fc->node = node;
  fc->fi = fi;
  fc->func_depth = s->n_fstack; /* 0 = module top (pushed first) */
  fc->next_slot = arity;
  fc->ret = ret;
  s->fstack[s->n_fstack++] = fc;
}

FuncInfo *funcinfo_new(Arena *a) {
  FuncInfo *fi = arena_alloc(a, sizeof(FuncInfo));
  return fi;
}

/* ================= prelude ============================================ */

typedef struct {
  const char *name;
  const char *p0;         /* param type text (or NULL for none) */
  const char *p1;         /* second param type text (or NULL) */
  int nparams;
  const char *ret;
} PreludeEnt;

static const PreludeEnt PRELUDE[] = {
  {"print", "Any", NULL, 1, "Void"},
  {"input", "Text", NULL, 1, "Text"},
  {"len", "Any", NULL, 1, "Int"},
  {"type_of", "Any", NULL, 1, "Text"},
  {"to_text", "Any", NULL, 1, "Text"},
  {"to_int", "Text", NULL, 1, "Int"},
  {"to_num", "Text", NULL, 1, "Num"},
  {"assert", "Bool", "Text", 2, "Void"},
};

int prelude_slot(const char *name) {
  for (int i = 0; i < (int)(sizeof PRELUDE / sizeof PRELUDE[0]); i++)
    if (strcmp(PRELUDE[i].name, name) == 0) return i;
  return -1;
}

static Type *named_type_str(Arena *a, const char *n) {
  if (!strcmp(n, "Int")) return type_int(a);
  if (!strcmp(n, "Num")) return type_num(a);
  if (!strcmp(n, "Bool")) return type_bool(a);
  if (!strcmp(n, "Text")) return type_text(a);
  if (!strcmp(n, "Void")) return type_void(a);
  if (!strcmp(n, "Nil")) return type_nil(a);
  if (!strcmp(n, "Any")) return type_any(a);
  if (!strcmp(n, "Func")) return type_func(a);
  if (!strcmp(n, "Error")) return type_error(a);
  return NULL;
}

static FuncSig *prelude_sig(Sema *s, int idx) {
  Arena *a = A(s);
  const PreludeEnt *e = &PRELUDE[idx];
  FuncSig *sig = arena_alloc(a, sizeof(FuncSig));
  sig->name = (char *)e->name;
  sig->nparams = e->nparams;
  sig->ptypes = arena_alloc(a, sizeof(Type *) * (size_t)e->nparams);
  sig->ptypes[0] = named_type_str(a, e->p0);
  if (e->nparams > 1) sig->ptypes[1] = named_type_str(a, e->p1);
  sig->ret = named_type_str(a, e->ret);
  return sig;
}

/* ================= type resolution ==================================== */

static Type *resolve_type(Sema *s, Type *t);

static RecordDef *find_record(Sema *s, const char *name, ModuleInfo **out_mod) {
  /* current module first */
  for (int i = 0; i < s->mod->n_syms; i++)
    if (s->mod->syms[i].kind == SYM_TYPE && strcmp(s->mod->syms[i].name, name) == 0) {
      *out_mod = s->mod;
      return s->mod->syms[i].rec;
    }
  /* then imported modules (must be unique) */
  RecordDef *found = NULL;
  ModuleInfo *fmod = NULL;
  for (int i = 0; i < s->used_mods.len; i++) {
    ModuleInfo *m = s->used_mods.items[i];
    for (int j = 0; j < m->n_syms; j++)
      if (m->syms[j].kind == SYM_TYPE && strcmp(m->syms[j].name, name) == 0) {
        if (found) { found = NULL; goto ambiguous; }
        found = m->syms[j].rec;
        fmod = m;
      }
  }
ambiguous:
  if (found) *out_mod = fmod;
  return found;
}

static Type *resolve_type(Sema *s, Type *t) {
  if (!t) return type_any(A(s));
  switch (t->kind) {
    case TY_INT: case TY_NUM: case TY_BOOL: case TY_TEXT: case TY_VOID:
    case TY_NIL: case TY_ANY: case TY_FUNC: case TY_ERROR: case TY_POISON:
      return t;
    case TY_LIST: return type_list(A(s), resolve_type(s, t->arg0));
    case TY_MAP: return type_map(A(s), resolve_type(s, t->arg0), resolve_type(s, t->arg1));
    case TY_RECORD: case TY_MODULE:
      return t;
    case TY_NAMED: {
      Type *prim = named_type_str(A(s), t->name);
      if (prim) return prim;
      /* qualified name: module.Type */
      const char *dot = strchr(t->name, '.');
      if (dot) {
        char modname[128];
        size_t ml = (size_t)(dot - t->name);
        if (ml >= sizeof modname) ml = sizeof modname - 1;
        memcpy(modname, t->name, ml);
        modname[ml] = 0;
        const char *tyname = dot + 1;
        Binding *mb = scope_find(s, modname);
        if (!mb || mb->kind != SYM_MODULE) {
          Node fake = {0};
          serr(s, &fake, "unknown module '%s' in type '%s' (did you 'use %s.'?)",
               modname, t->name, modname);
          return type_poison(A(s));
        }
        for (int i = 0; i < mb->mod->n_syms; i++)
          if (mb->mod->syms[i].kind == SYM_TYPE && strcmp(mb->mod->syms[i].name, tyname) == 0)
            return type_record(A(s), mb->mod->syms[i].rec);
        Node fake = {0};
        serr(s, &fake, "module '%s' has no type '%s'", modname, tyname);
        return type_poison(A(s));
      }
      ModuleInfo *owner = NULL;
      RecordDef *rec = find_record(s, t->name, &owner);
      if (!rec) {
        Node fake = {0};
        serr(s, &fake, "unknown type '%s'", t->name);
        return type_poison(A(s));
      }
      return type_record(A(s), rec);
    }
  }
  return type_any(A(s));
}

/* ================= captures ============================================ */

static FuncInfo *finfo(Sema *s, int depth) { return s->fstack[depth]->fi; }

/* Make `b` reachable from function `depth`'s closure; returns the upvalue
 * index inside function `depth`. */
static int capture_into(Sema *s, Binding *b, int depth) {
  FuncInfo *fi = finfo(s, depth);
  if (!fi) { /* module top has no closure; shouldn't happen for globals */ return -1; }
  for (int i = 0; i < fi->n_caps; i++)
    if (fi->caps[i].bind == b) return i;

  int src_is_upval = 0, src_index = 0;
  if (depth == b->func_depth + 1) {
    /* source: local slot in the declaring frame — must be boxed */
    src_is_upval = 0;
    src_index = b->slot;
    binding_capture(b);
    if (b->param_idx >= 0) {
      FuncInfo *dfi = finfo(s, b->func_depth);
      if (dfi && dfi->param_captured) dfi->param_captured[b->param_idx] = 1;
    }
  } else {
    /* source: upvalue of the next-inner function */
    src_is_upval = 1;
    src_index = capture_into(s, b, depth - 1);
    if (src_index < 0) return -1;
  }
  if (fi->n_caps == fi->cap_caps) {
    /* FuncInfo lives in the arena — grow its capture list there too, so the
     * session's arena_free releases everything (no stray heap pointers). */
    int newcap = fi->cap_caps ? fi->cap_caps * 2 : 8;
    Capture *q = arena_alloc(A(s), sizeof(Capture) * (size_t)newcap);
    if (fi->caps)
      memcpy(q, fi->caps, sizeof(Capture) * (size_t)fi->n_caps);
    fi->caps = q;
    fi->cap_caps = newcap;
  }
  Capture *c = &fi->caps[fi->n_caps++];
  c->is_upval = src_is_upval;
  c->index = src_index;
  c->name = b->name;
  c->bind = b;
  return fi->n_caps - 1;
}

/* ================= symbol helpers ===================================== */

static void export_sym(Sema *s, const char *name, SymKind kind, Type *ty,
                       FuncSig *sig, RecordDef *rec, int is_fix, int slot) {
  ModuleInfo *m = s->mod;
  m->syms = arena_grow(A(s), m->syms, m->n_syms, sizeof(Sym));
  Sym *sy = &m->syms[m->n_syms++];
  sy->name = arena_strdup(A(s), name);
  sy->kind = kind;
  sy->ty = ty;
  sy->sig = sig;
  sy->rec = rec;
  sy->is_fix = is_fix;
  sy->slot = slot;
}

static int alloc_global(Sema *s, Node *n, const char *name) {
  (void)name;
  if (s->next_global >= 65535) {
    serr(s, n, "too many global variables in module '%s'", s->mod->name);
    return 0;
  }
  return s->next_global++;
}

/* ================= expression analysis ================================= */

static Type *sema_expr(Sema *s, Node *e);
static Node *widen_num(Sema *s, Node *e, Type *got, Type *want);

static int always_returns(Node *n);

static int stmt_list_returns(Node *blk) {
  if (!blk || blk->n_items == 0) return 0;
  return always_returns(blk->items[blk->n_items - 1]);
}

static int always_returns(Node *n) {
  if (!n) return 0;
  switch (n->kind) {
    case N_RETURN: case N_RAISE: return 1;
    case N_BLOCK: return stmt_list_returns(n);
    case N_IF: return n->b && always_returns(n->b) && n->c && always_returns(n->c);
    case N_ATTEMPT: return always_returns(n->a) && always_returns(n->d);
    default: return 0;
  }
}

static int sig_check_call(Sema *s, Node *call, FuncSig *sig) {
  if (call->n_items != sig->nparams) {
    serr(s, call, "function '%s' expects %d argument%s but got %d",
         sig->name ? sig->name : "function", sig->nparams,
         sig->nparams == 1 ? "" : "s", call->n_items);
    return 0;
  }
  int ok = 1;
  for (int i = 0; i < call->n_items; i++) {
    Type *at = sema_expr(s, call->items[i]);
    call->items[i] = widen_num(s, call->items[i], at, sig->ptypes[i]);
    if (!type_compatible(sig->ptypes[i], at)) {
      char *want = type_to_string(A(s), sig->ptypes[i]);
      char *got = type_to_string(A(s), at);
      serr(s, call->items[i], "argument %d of '%s': expected %s, got %s",
           i + 1, sig->name ? sig->name : "function", want, got);
      ok = 0;
    }
  }
  return ok;
}

/* Element-type join for list/map literals (spec 5.2): equal types stay,
 * an Int/Num pair widens to Num (spec 5.3), anything else falls to Any.
 * T-1 fix: [1, 2.5] is List[Num], no longer List[Any], so it cannot be
 * assigned to List[Int]. */
static Type *lit_join(Arena *a, Type *j, Type *et) {
  if (!j) return et;
  if (type_eq(j, et)) return j;
  if ((j->kind == TY_INT && et->kind == TY_NUM) ||
      (j->kind == TY_NUM && et->kind == TY_INT))
    return type_num(a);
  return type_any(a);
}

static Type *sema_binary(Sema *s, Node *e) {
  Type *lt = sema_expr(s, e->a);
  Type *rt = sema_expr(s, e->b);
  Arena *a = A(s);
  if (lt->kind == TY_POISON || rt->kind == TY_POISON) return type_poison(a);
  int op = e->op;
  if (op == TK_AND || op == TK_OR) {
    if (lt->kind != TY_BOOL || rt->kind != TY_BOOL) {
      serr(s, e, "'and'/'or' require Bool operands, got %s and %s",
           type_to_string(a, lt), type_to_string(a, rt));
      return type_poison(a);
    }
    return type_bool(a);
  }
  if (op == TK_EQEQ || op == TK_BANG_EQ) {
    if (!type_compatible(lt, rt) && !type_compatible(rt, lt)) {
      serr(s, e, "cannot compare %s with %s",
           type_to_string(a, lt), type_to_string(a, rt));
      return type_poison(a);
    }
    return type_bool(a);
  }
  if (op == TK_LT || op == TK_LE || op == TK_GT || op == TK_GE) {
    /* spec 5.3: comparison of an Any operand is allowed; the VM coerces
     * a mixed Int/Num pair and validates kinds at runtime */
    int lok = lt->kind == TY_INT || lt->kind == TY_NUM ||
              lt->kind == TY_TEXT || lt->kind == TY_ANY;
    int rok = rt->kind == TY_INT || rt->kind == TY_NUM ||
              rt->kind == TY_TEXT || rt->kind == TY_ANY;
    if (!lok || !rok || (lt->kind != rt->kind &&
                         lt->kind != TY_ANY && rt->kind != TY_ANY)) {
      serr(s, e, "cannot order %s with %s",
           type_to_string(a, lt), type_to_string(a, rt));
      return type_poison(a);
    }
    return type_bool(a);
  }
  /* arithmetic */
  if (op == TK_PLUS && lt->kind == TY_TEXT && rt->kind == TY_TEXT) return type_text(a);
  if (lt->kind == TY_ANY || rt->kind == TY_ANY) {
    /* spec 5.3: a mixed Int/Num pair arriving through Any is coerced.
     * The static result is Num: an all-Int runtime pair materializes via
     * OP_TONUM (codegen), so Num-typed positions hold Num values. */
    int lok = lt->kind == TY_INT || lt->kind == TY_NUM || lt->kind == TY_ANY;
    int rok = rt->kind == TY_INT || rt->kind == TY_NUM || rt->kind == TY_ANY;
    if (!lok || !rok) {
      serr(s, e, "operator requires two Int or two Num operands, got %s and %s",
           type_to_string(a, lt), type_to_string(a, rt));
      return type_poison(a);
    }
    return type_num(a);
  }
  if (lt->kind != rt->kind || (lt->kind != TY_INT && lt->kind != TY_NUM)) {
    serr(s, e, "operator requires two Int or two Num operands, got %s and %s",
         type_to_string(a, lt), type_to_string(a, rt));
    return type_poison(a);
  }
  return lt;
}

static Type *sema_call(Sema *s, Node *e) {
  Type *ct = sema_expr(s, e->a);
  Arena *a = A(s);
  if (ct->kind != TY_FUNC) {
    if (ct->kind != TY_POISON)
      serr(s, e, "value of type %s is not callable", type_to_string(a, ct));
    for (int i = 0; i < e->n_items; i++) sema_expr(s, e->items[i]);
    return type_poison(a);
  }
  FuncSig *sig = e->a->sig; /* annotated on ident/member when known */
  if (sig) {
    sig_check_call(s, e, sig);
    return sig->ret ? sig->ret : type_void(a);
  }
  /* dynamic call through a Func-typed value: arity checked at runtime */
  for (int i = 0; i < e->n_items; i++) sema_expr(s, e->items[i]);
  return type_any(a);
}

static Type *sema_index(Sema *s, Node *e) {
  Type *ot = sema_expr(s, e->a);
  Type *it = sema_expr(s, e->b);
  Arena *a = A(s);
  if (ot->kind == TY_POISON || it->kind == TY_POISON) return type_poison(a);
  switch (ot->kind) {
    case TY_LIST:
      if (it->kind != TY_INT) {
        serr(s, e->b, "list index must be Int, got %s", type_to_string(a, it));
        return type_poison(a);
      }
      return ot->arg0 ? ot->arg0 : type_any(a);
    case TY_MAP:
      if (!type_compatible(ot->arg0, it) && !type_compatible(it, ot->arg0)) {
        serr(s, e->b, "map key must be %s, got %s",
             type_to_string(a, ot->arg0), type_to_string(a, it));
        return type_poison(a);
      }
      return ot->arg1 ? ot->arg1 : type_any(a);
    case TY_TEXT:
      if (it->kind != TY_INT) {
        serr(s, e->b, "text index must be Int, got %s", type_to_string(a, it));
        return type_poison(a);
      }
      return type_text(a);
    default:
      serr(s, e, "type %s cannot be indexed", type_to_string(a, ot));
      return type_poison(a);
  }
}

static Type *sema_member(Sema *s, Node *e) {
  Type *ot = sema_expr(s, e->a);
  Arena *a = A(s);
  if (ot->kind == TY_POISON) return type_poison(a);
  if (ot->kind == TY_MODULE) {
    ModuleInfo *m = ot->mi;
    for (int i = 0; i < m->n_syms; i++) {
      Sym *sy = &m->syms[i];
      if (strcmp(sy->name, e->name) != 0) continue;
      if (sy->kind == SYM_TYPE) {
        serr(s, e, "'%s' is a type, not a value", e->name);
        return type_poison(a);
      }
      if (sy->kind == SYM_FUNCTION) {
        e->sig = sy->sig;
        return type_func(a);
      }
      return sy->ty ? sy->ty : type_any(a);
    }
    serr(s, e, "module '%s' has no member '%s'", m->name, e->name);
    return type_poison(a);
  }
  if (ot->kind == TY_RECORD) {
    RecordDef *rec = ot->rec;
    for (int i = 0; i < rec->nfields; i++)
      if (strcmp(rec->field_names[i], e->name) == 0)
        return rec->field_types ? rec->field_types[i] : type_any(a);
    serr(s, e, "type '%s' has no field '%s'", rec->name, e->name);
    return type_poison(a);
  }
  if (ot->kind == TY_ERROR &&
      (strcmp(e->name, "message") == 0 || strcmp(e->name, "kind") == 0))
    return type_text(a);
  serr(s, e, "type %s has no member '%s'", type_to_string(a, ot), e->name);
  return type_poison(a);
}

static Type *sema_ident(Sema *s, Node *e) {
  Arena *a = A(s);
  Binding *b = scope_find(s, e->name);
  if (b) {
    if (b->kind == SYM_TYPE) {
      serr(s, e, "'%s' is a type, not a value", e->name);
      return type_poison(a);
    }
    e->sig = b->sig;
    e->mod = b->mod;
    if (b->is_global) {
      e->res = RES_GLOBAL;
      e->slot = b->slot;
      e->is_cell = 0;
      return b->ty ? b->ty : type_any(a);
    }
    int cur = fc_top(s)->func_depth;
    if (b->func_depth == cur) {
      e->res = RES_LOCAL;
      e->slot = b->slot;
      e->is_cell = b->captured;
      binding_add_ref(b, e);
      return b->ty ? b->ty : type_any(a);
    }
    /* captured from an enclosing function */
    int idx = capture_into(s, b, cur);
    if (idx < 0) return type_poison(a);
    e->res = RES_UPVAL;
    e->slot = idx;
    e->is_cell = 1;
    return b->ty ? b->ty : type_any(a);
  }
  int ps = prelude_slot(e->name);
  if (ps >= 0) {
    e->res = RES_GLOBAL;
    e->slot = ps;
    e->sig = prelude_sig(s, ps);
    return type_func(a); /* a callable; the signature rides on e->sig */
  }
  serr(s, e, "undefined name '%s'", e->name);
  return type_poison(a);
}

/* Left-deep chains (`1+1+...`) recurse once per term in sema/codegen;
 * measured (ASan): crash at ~30000, safe at 20000. Reject before that. */
#define POR_MAX_SEMA_DEPTH 16000

static Type *sema_expr_inner(Sema *s, Node *e) {
  if (!e) return type_any(A(s));
  Arena *a = A(s);
  Type *t;
  switch (e->kind) {
    case N_INT: t = type_int(a); break;
    case N_FLOAT: t = type_num(a); break;
    case N_STR: t = type_text(a); break;
    case N_BOOL: t = type_bool(a); break;
    case N_NIL: t = type_nil(a); break;
    case N_IDENT: t = sema_ident(s, e); break;
    case N_BINARY: t = sema_binary(s, e); break;
    case N_UNARY: {
      Type *at = sema_expr(s, e->a);
      if (at->kind == TY_POISON) { t = type_poison(a); break; }
      if (e->op == TK_NOT) {
        if (at->kind != TY_BOOL) {
          serr(s, e, "'not' requires a Bool, got %s", type_to_string(a, at));
          t = type_poison(a);
        } else t = type_bool(a);
      } else { /* unary minus */
        if (at->kind != TY_INT && at->kind != TY_NUM) {
          serr(s, e, "cannot negate %s", type_to_string(a, at));
          t = type_poison(a);
        } else t = at;
      }
      break;
    }
    case N_CALL: t = sema_call(s, e); break;
    case N_WIDEN: t = e->type ? e->type : type_num(a); break;
    case N_INDEX: t = sema_index(s, e); break;
    case N_MEMBER: t = sema_member(s, e); break;
    case N_LISTLIT: {
      Type *elem = NULL;
      for (int i = 0; i < e->n_items; i++) {
        Type *et = sema_expr(s, e->items[i]);
        if (et->kind == TY_POISON) { elem = type_any(a); continue; }
        elem = lit_join(a, elem, et);
      }
      t = type_list(a, elem ? elem : type_any(a));
      break;
    }
    case N_MAPLIT: {
      Type *kt = NULL, *vt = NULL;
      for (int i = 0; i < e->n_items; i++) {
        Type *k = sema_expr(s, e->items[i]);
        Type *v = sema_expr(s, e->items2[i]);
        if (k->kind != TY_POISON) kt = lit_join(a, kt, k);
        if (v->kind != TY_POISON) vt = lit_join(a, vt, v);
      }
      t = type_map(a, kt ? kt : type_any(a), vt ? vt : type_any(a));
      break;
    }
    case N_RECLIT: {
      RecordDef *rec = NULL;
      ModuleInfo *owner = NULL;
      rec = find_record(s, e->name, &owner);
      if (!rec) {
        serr(s, e, "unknown type '%s' in record literal", e->name);
        for (int i = 0; i < e->n_items; i++) sema_expr(s, e->items[i]);
        t = type_poison(a);
        break;
      }
      e->rec = rec;
      e->ord = arena_alloc(a, sizeof(int) * (size_t)(e->n_items > 0 ? e->n_items : 1));
      char *seen = arena_alloc(a, (size_t)rec->nfields);
      int ok = 1;
      for (int i = 0; i < e->n_items; i++) {
        int j = -1;
        for (int k = 0; k < rec->nfields; k++)
          if (strcmp(rec->field_names[k], e->names[i]) == 0) { j = k; break; }
        if (j < 0) {
          serr(s, e, "type '%s' has no field '%s'", rec->name, e->names[i]);
          ok = 0;
        } else if (seen[j]) {
          serr(s, e, "duplicate field '%s' in %s literal", e->names[i], rec->name);
          ok = 0;
        } else {
          seen[j] = 1;
          e->ord[i] = j;
        }
        Type *ft = sema_expr(s, e->items[i]);
        if (j >= 0 && rec->field_types) {
          e->items[i] = widen_num(s, e->items[i], ft, rec->field_types[j]);
          ft = e->items[i]->type ? e->items[i]->type : ft;
        }
        if (j >= 0 && rec->field_types && !type_compatible(rec->field_types[j], ft)) {
          char *want = type_to_string(a, rec->field_types[j]);
          char *got = type_to_string(a, ft);
          serr(s, e->items[i], "field '%s': expected %s, got %s", e->names[i], want, got);
          ok = 0;
        }
      }
      for (int k = 0; k < rec->nfields; k++)
        if (!seen[k]) {
          serr(s, e, "missing field '%s' in %s literal", rec->field_names[k], rec->name);
          ok = 0;
        }
      if (!ok) { t = type_poison(a); break; }
      t = type_record(a, rec);
      break;
    }
    case N_FUNCEXPR:
    case N_FUNCDECL: {
      /* function expressions only appear in expression position */
      sema_function(s, e);
      t = type_func(a);
      break;
    }
    default:
      serr(s, e, "internal: unexpected expression node %s", node_kind_name(e->kind));
      t = type_poison(a);
  }
  e->type = t;
  return t;
}

/* ================= function analysis =================================== */

/* Resolve the signature annotations into n->sig / n->ret / param types. */
static void resolve_function_signature(Sema *s, Node *n) {
  Arena *a = A(s);
  FuncInfo *fi = n->fi;
  fi->nparams = n->n_items;
  fi->arity = n->n_items;
  Type **ptypes = arena_alloc(a, sizeof(Type *) * (size_t)(n->n_items ? n->n_items : 1));
  for (int i = 0; i < n->n_items; i++) {
    ptypes[i] = resolve_type(s, n->items[i]->type);
    n->items[i]->type = ptypes[i];
  }
  Type *ret = n->ret ? resolve_type(s, n->ret) : type_void(a);
  n->ret = ret;
  fi->param_captured = arena_alloc(a, (size_t)(n->n_items ? n->n_items : 1));

  FuncSig *sig = arena_alloc(a, sizeof(FuncSig));
  sig->name = n->name ? arena_strdup(a, n->name) : NULL; /* AST is per-round */
  sig->ptypes = ptypes;
  sig->nparams = n->n_items;
  sig->ret = ret;
  n->sig = sig;
}

/* Bind a named function in the ENCLOSING scope (before body analysis,
 * so recursion resolves). Used both by sema_function and the top-level
 * hoist pass. */
static void bind_function_name(Sema *s, Node *n) {
  Arena *a = A(s);
  if (n->kind == N_FUNCDECL) {
    int top_level = (s->n_scopes == 1);
    /* redeclaration check in the current scope only */
    Scope *cur = s->scopes[s->n_scopes - 1];
    int dup = 0;
    for (int i = 0; i < cur->n; i++)
      if (strcmp(cur->binds[i].name, n->name) == 0) dup = 1;
    if (dup) {
      serr(s, n, "'%s' is already declared in this scope", n->name);
    } else {
      Binding *b = bind_add(s, n->name);
      b->kind = SYM_FUNCTION;
      b->ty = type_func(a);
      b->sig = n->sig;
      b->func_depth = fc_top(s)->func_depth;
      b->decl = n;
      if (top_level) {
        b->is_global = 1;
        b->slot = alloc_global(s, n, n->name);
        n->slot = b->slot;
        n->res = RES_GLOBAL;
        export_sym(s, n->name, SYM_FUNCTION, type_func(a), n->sig, NULL, 0, b->slot);
      } else {
        b->slot = fc_top(s)->next_slot++;
        n->slot = b->slot;
        n->res = RES_LOCAL;
      }
    }
  }
}

void sema_function(Sema *s, Node *n) {
  Arena *a = A(s);
  if (!n->fi) n->fi = funcinfo_new(a);
  if (!n->sig) {
    /* not yet hoisted: resolve signature and bind now (nested and
     * anonymous functions, and top-level items the hoist pass deferred) */
    resolve_function_signature(s, n);
    if (n->kind == N_FUNCDECL) bind_function_name(s, n);
  }

  /* analyze the body in a fresh function context */
  push_fctx(s, n, n->fi, n->ret, n->n_items);
  push_scope(s, 0);
  for (int i = 0; i < n->n_items; i++) {
    Node *p = n->items[i];
    Binding *b = bind_add(s, p->name);
    b->kind = SYM_VALUE;
    b->ty = p->type;
    b->func_depth = fc_top(s)->func_depth;
    b->param_idx = i;
    b->decl = n;
    b->slot = i;
    p->slot = i;
    p->res = RES_LOCAL;
  }
  Node *body = n->kind == N_FUNCDECL || n->kind == N_FUNCEXPR ? n->a : NULL;
  if (body) sema_block(s, body);
  if (n->ret->kind != TY_VOID && body && !always_returns(body))
    serr(s, n, "function '%s' may finish without returning a %s value",
         n->name ? n->name : "function", type_to_string(a, n->ret));
  n->fi->n_slots = fc_top(s)->next_slot;
  pop_scope(s);
  s->n_fstack--;
}

/* ================= statement analysis ================================== */

/* Int -> Num widening: wrap the analyzed expression in an explicit runtime
 * conversion so Num-typed slots actually hold Num values. */
static Type *sema_expr(Sema *s, Node *e) {
  if (++s->expr_depth > POR_MAX_SEMA_DEPTH) {
    if (!s->depth_reported) { /* sibling leaves at the boundary re-enter */
      serr(s, e, "expression too deeply nested (limit %d)", POR_MAX_SEMA_DEPTH);
      s->depth_reported = 1;
    }
    s->expr_depth--;
    return type_poison(A(s));
  }
  Type *t = sema_expr_inner(s, e);
  s->expr_depth--;
  return t;
}

static Node *widen_num(Sema *s, Node *e, Type *got, Type *want) {
  if (!e || !want || !got) return e;
  if (want->kind == TY_NUM && got->kind == TY_INT) {
    Node *w = node_new(A(s), N_WIDEN, e->line, e->col, e->file);
    w->a = e;
    w->type = want;
    return w;
  }
  return e;
}

static void check_assign_type(Sema *s, Node *where, Type *want, Type *got) {
  if (!type_compatible(want, got)) {
    char *w = type_to_string(A(s), want);
    char *g = type_to_string(A(s), got);
    serr(s, where, "cannot assign %s to %s", g, w);
  }
}

static void sema_decl(Sema *s, Node *n) { /* N_LET / N_FIX */
  Arena *a = A(s);
  Type *ann = n->type ? resolve_type(s, n->type) : NULL;
  n->type = ann;
  Type *it = sema_expr(s, n->a);
  if (ann) {
    check_assign_type(s, n, ann, it);
    n->a = widen_num(s, n->a, it, ann);
    if (ann->kind == TY_NIL) serr(s, n, "invalid type annotation");
  } else {
    if (it->kind == TY_NIL) {
      serr(s, n, "cannot infer a type from nil; add an annotation (e.g. 'as Any')");
      it = type_poison(a);
    }
    ann = it;
  }
  n->type = ann;

  int top_level = (s->n_scopes == 1);
  Scope *cur = s->scopes[s->n_scopes - 1];
  for (int i = 0; i < cur->n; i++)
    if (strcmp(cur->binds[i].name, n->name) == 0) {
      serr(s, n, "'%s' is already declared in this scope", n->name);
      return;
    }
  Binding *b = bind_add(s, n->name);
  b->kind = SYM_VALUE;
  b->ty = ann;
  b->is_fix = (n->kind == N_FIX);
  b->func_depth = fc_top(s)->func_depth;
  b->decl = n;
  if (top_level) {
    b->is_global = 1;
    b->slot = alloc_global(s, n, n->name);
    n->slot = b->slot;
    n->res = RES_GLOBAL;
    export_sym(s, n->name, SYM_VALUE, ann, NULL, NULL, b->is_fix, b->slot);
  } else {
    b->slot = fc_top(s)->next_slot++;
    n->slot = b->slot;
    n->res = RES_LOCAL;
  }
}

static void sema_set(Sema *s, Node *n) {
  Arena *a = A(s);
  Type *vt = sema_expr(s, n->b);
  Node *lv = n->a;
  switch (lv->kind) {
    case N_IDENT: {
      Binding *b = scope_find(s, lv->name);
      if (!b) {
        int ps = prelude_slot(lv->name);
        if (ps >= 0) serr(s, lv, "prelude function '%s' cannot be assigned", lv->name);
        else serr(s, lv, "cannot assign to undeclared name '%s'", lv->name);
        return;
      }
      if (b->kind == SYM_TYPE) { serr(s, lv, "cannot assign to type '%s'", lv->name); return; }
      if (b->kind == SYM_MODULE) { serr(s, lv, "cannot assign to module '%s'", lv->name); return; }
      if (b->is_fix) { serr(s, lv, "'%s' is declared with 'fix' and cannot be changed", lv->name); return; }
      sema_expr(s, lv);
      if (b->ty) {
        check_assign_type(s, n, b->ty, vt);
        n->b = widen_num(s, n->b, vt, b->ty);
      }
      return;
    }
    case N_INDEX: {
      Type *ot = sema_expr(s, lv->a);
      Type *it = sema_expr(s, lv->b);
      if (ot->kind == TY_POISON) return;
      if (ot->kind == TY_TEXT) { serr(s, lv, "Text is immutable; use Strings.slice"); return; }
      if (ot->kind == TY_LIST) {
        if (it->kind != TY_INT) serr(s, lv->b, "list index must be Int");
        if (ot->arg0) {
          check_assign_type(s, n, ot->arg0, vt);
          n->b = widen_num(s, n->b, vt, ot->arg0);
        }
        return;
      }
      if (ot->kind == TY_MAP) {
        if (ot->arg1) {
          check_assign_type(s, n, ot->arg1, vt);
          n->b = widen_num(s, n->b, vt, ot->arg1);
        }
        return;
      }
      serr(s, lv, "type %s cannot be indexed", type_to_string(a, ot));
      return;
    }
    case N_MEMBER: {
      Type *ot = sema_expr(s, lv->a);
      if (ot->kind == TY_POISON) return;
      if (ot->kind == TY_RECORD) {
        RecordDef *rec = ot->rec;
        for (int i = 0; i < rec->nfields; i++)
          if (strcmp(rec->field_names[i], lv->name) == 0) {
            if (rec->field_types) {
              check_assign_type(s, n, rec->field_types[i], vt);
              n->b = widen_num(s, n->b, vt, rec->field_types[i]);
            }
            return;
          }
        serr(s, lv, "type '%s' has no field '%s'", rec->name, lv->name);
        return;
      }
      if (ot->kind == TY_MODULE) { serr(s, lv, "cannot assign to module member '%s'", lv->name); return; }
      serr(s, lv, "cannot assign to a member of %s", type_to_string(a, ot));
      return;
    }
    default:
      serr(s, lv, "invalid assignment target");
  }
}

static void sema_forin(Sema *s, Node *n) {
  Arena *a = A(s);
  Type *it = sema_expr(s, n->a);
  Type *vt = type_any(a);
  if (it->kind == TY_LIST) vt = it->arg0 ? it->arg0 : type_any(a);
  else if (it->kind == TY_MAP) vt = it->arg0 ? it->arg0 : type_any(a);
  else if (it->kind == TY_TEXT) vt = type_text(a);
  else if (it->kind != TY_POISON)
    serr(s, n->a, "cannot iterate over %s (expected List, Map or Text)", type_to_string(a, it));

  push_scope(s, 0);
  Binding *b = bind_add(s, n->name);
  b->kind = SYM_VALUE;
  b->ty = vt;
  b->func_depth = fc_top(s)->func_depth;
  b->decl = n;
  b->slot = fc_top(s)->next_slot++;
  n->slot = b->slot;
  n->type = vt;

  fc_top(s)->loop_depth++;
  sema_block(s, n->b);
  fc_top(s)->loop_depth--;
  pop_scope(s);
}

static void sema_forrange(Sema *s, Node *n) {
  Arena *a = A(s);
  Type *ft = sema_expr(s, n->a);
  Type *tt = sema_expr(s, n->b);
  if (ft->kind != TY_INT) serr(s, n->a, "'from' bound must be Int, got %s", type_to_string(a, ft));
  if (tt->kind != TY_INT) serr(s, n->b, "'to' bound must be Int, got %s", type_to_string(a, tt));
  if (n->c) {
    Type *st = sema_expr(s, n->c);
    if (st->kind != TY_INT) serr(s, n->c, "'by' step must be Int, got %s", type_to_string(a, st));
  }
  push_scope(s, 0);
  Binding *b = bind_add(s, n->name);
  b->kind = SYM_VALUE;
  b->ty = type_int(a);
  b->func_depth = fc_top(s)->func_depth;
  b->decl = n;
  b->slot = fc_top(s)->next_slot++;
  n->slot = b->slot;
  n->type = type_int(a);
  /* hidden temp slots: n->i = 'to' limit, n->flag = 'by' step */
  n->i = fc_top(s)->next_slot++;
  n->flag = fc_top(s)->next_slot++;

  fc_top(s)->loop_depth++;
  sema_block(s, n->d);
  fc_top(s)->loop_depth--;
  pop_scope(s);
}

static void sema_stmt(Sema *s, Node *n) {
  Arena *a = A(s);
  switch (n->kind) {
    case N_LET: case N_FIX: sema_decl(s, n); break;
    case N_SET: sema_set(s, n); break;
    case N_EXPRSTMT: sema_expr(s, n->a); break;
    case N_IF: {
      Type *c = sema_expr(s, n->a);
      if (c->kind != TY_BOOL && c->kind != TY_POISON)
        serr(s, n->a, "if condition must be Bool, got %s", type_to_string(a, c));
      sema_block(s, n->b);
      if (n->c) {
        if (n->c->kind == N_IF) sema_stmt(s, n->c);
        else sema_block(s, n->c);
      }
      break;
    }
    case N_WHILE: {
      Type *c = sema_expr(s, n->a);
      if (c->kind != TY_BOOL && c->kind != TY_POISON)
        serr(s, n->a, "while condition must be Bool, got %s", type_to_string(a, c));
      fc_top(s)->loop_depth++;
      sema_block(s, n->b);
      fc_top(s)->loop_depth--;
      break;
    }
    case N_FORIN: sema_forin(s, n); break;
    case N_FORRANGE: sema_forrange(s, n); break;
    case N_RETURN: {
      FuncCtx *fc = fc_top(s);
      if (fc->func_depth == 0) {
        serr(s, n, "'return' outside of a function");
        if (n->a) sema_expr(s, n->a);
        break;
      }
      if (n->a) {
        Type *t = sema_expr(s, n->a);
        if (fc->ret->kind == TY_VOID)
          serr(s, n, "cannot return a value from a Void function");
        else {
          check_assign_type(s, n, fc->ret, t);
          n->a = widen_num(s, n->a, t, fc->ret);
        }
      } else {
        if (fc->ret->kind != TY_VOID)
          serr(s, n, "function must return a %s value", type_to_string(a, fc->ret));
      }
      break;
    }
    case N_BREAK: case N_CONTINUE:
      if (fc_top(s)->loop_depth == 0)
        serr(s, n, "'%s' outside of a loop", n->kind == N_BREAK ? "break" : "continue");
      break;
    case N_RAISE: sema_expr(s, n->a); break;
    case N_ATTEMPT: {
      fc_top(s)->try_depth++;
      sema_block(s, n->a);
      fc_top(s)->try_depth--;
      fc_top(s)->try_depth++; /* rescue body also inside the handler scope */
      push_scope(s, 0);
      if (n->name) {
        if (n->type) {
          Type *rt = resolve_type(s, n->type);
          if (rt->kind != TY_ERROR && rt->kind != TY_ANY)
            serr(s, n, "rescue binding must be 'Error' (runtime errors are Error values)");
        }
        Binding *b = bind_add(s, n->name);
        b->kind = SYM_VALUE;
        b->ty = type_error(a);
        b->func_depth = fc_top(s)->func_depth;
        b->decl = n;
        b->slot = fc_top(s)->next_slot++;
        n->slot = b->slot;
      }
      sema_block(s, n->d);
      pop_scope(s);
      fc_top(s)->try_depth--;
      break;
    }
    case N_FUNCDECL: sema_function(s, n); break;
    case N_USE: {
      if (s->n_scopes != 1) { serr(s, n, "'use' is only allowed at module top level"); break; }
      if (!s->env->use_hook) { serr(s, n, "module loading unavailable"); break; }
      ModuleInfo *m = s->env->use_hook(s->env->use_ud, n->name, n->s,
                                       s->from_dir, n->line, n->col);
      if (!m) break; /* error already reported */
      Binding *prev = scope_find(s, n->name ? n->name : m->name);
      if (prev) {
        if (prev->kind == SYM_MODULE && prev->mod == m) { n->mod = m; n->slot = prev->slot; break; }
        serr(s, n, "'%s' is already declared", n->name ? n->name : m->name);
        break;
      }
      vec_push(&s->used_mods, m);
      const char *bname = n->name ? n->name : m->name;
      Binding *b = bind_add(s, bname);
      b->kind = SYM_MODULE;
      b->mod = m;
      b->ty = type_module(a, m);
      b->is_global = 1;
      b->func_depth = 0;
      b->slot = alloc_global(s, n, bname);
      b->decl = n;
      n->slot = b->slot;
      n->res = RES_GLOBAL;
      n->mod = m;
      export_sym(s, bname, SYM_MODULE, b->ty, NULL, NULL, 1, b->slot);
      break;
    }
    case N_TYPEDECL: {
      if (n->rec) break; /* already analyzed by the hoist pass */
      if (s->n_scopes != 1) { serr(s, n, "type declarations are only allowed at module top level"); break; }
      for (int i = 0; i < s->mod->n_syms; i++)
        if (s->mod->syms[i].kind == SYM_TYPE && strcmp(s->mod->syms[i].name, n->name) == 0) {
          serr(s, n, "type '%s' is already declared", n->name);
          return;
        }
      RecordDef *rec = arena_alloc(a, sizeof(RecordDef));
      rec->name = arena_strdup(a, n->name);
      rec->nfields = n->n_items;
      rec->field_names = arena_alloc(a, sizeof(char *) * (size_t)(n->n_items ? n->n_items : 1));
      rec->field_len = arena_alloc(a, sizeof(int) * (size_t)(n->n_items ? n->n_items : 1));
      rec->field_types = arena_alloc(a, sizeof(Type *) * (size_t)(n->n_items ? n->n_items : 1));
      rec->global_idx = -1; /* assigned when appended to the image */
      rec->owner = s->mod;
      for (int i = 0; i < n->n_items; i++) {
        rec->field_names[i] = arena_strdup(a, n->items[i]->name);
        rec->field_len[i] = (int)strlen(n->items[i]->name);
        rec->field_types[i] = type_any(a);
      }
      n->rec = rec;
      export_sym(s, n->name, SYM_TYPE, type_record(a, rec), NULL, rec, 1, -1);
      /* register a value binding so `Point{..}` and `as Point` resolve;
       * referencing it as a value errors in sema_ident */
      Binding *b = bind_add(s, n->name);
      b->kind = SYM_TYPE;
      b->rec = rec;
      b->is_global = 1;
      b->slot = -1;
      /* resolve field types now that the name is registered */
      for (int i = 0; i < n->n_items; i++) {
        Type *ft = resolve_type(s, n->items[i]->type);
        n->items[i]->type = ft;
        rec->field_types[i] = ft;
      }
      break;
    }
    case N_NATIVEDECL: {
      if (s->n_scopes != 1) { serr(s, n, "native declarations are only allowed at module top level"); break; }
      FuncInfo *fi = funcinfo_new(a);
      n->fi = fi;
      Type **ptypes = arena_alloc(a, sizeof(Type *) * (size_t)(n->n_items ? n->n_items : 1));
      for (int i = 0; i < n->n_items; i++) {
        ptypes[i] = resolve_type(s, n->items[i]->type);
        n->items[i]->type = ptypes[i];
        n->items[i]->slot = i;
      }
      Type *ret = n->ret ? resolve_type(s, n->ret) : type_void(a);
      n->ret = ret;
      fi->nparams = fi->arity = n->n_items;
      FuncSig *sig = arena_alloc(a, sizeof(FuncSig));
      sig->name = n->name ? arena_strdup(a, n->name) : NULL; /* AST is per-round */
      sig->ptypes = ptypes;
      sig->nparams = n->n_items;
      sig->ret = ret;
      n->sig = sig;
      Binding *b = bind_add(s, n->name);
      b->kind = SYM_FUNCTION;
      b->ty = type_func(a);
      b->sig = sig;
      b->is_global = 1;
      b->func_depth = 0;
      b->slot = alloc_global(s, n, n->name);
      b->decl = n;
      n->slot = b->slot;
      n->res = RES_GLOBAL;
      export_sym(s, n->name, SYM_FUNCTION, type_func(a), sig, NULL, 0, b->slot);
      break;
    }
    case N_BLOCK: sema_block(s, n); break;
    default:
      serr(s, n, "internal: unexpected statement %s", node_kind_name(n->kind));
  }
}

static void sema_block(Sema *s, Node *blk) {
  push_scope(s, 0);
  for (int i = 0; i < blk->n_items; i++)
    sema_stmt(s, blk->items[i]);
  pop_scope(s);
}

/* ================= entry point ========================================= */

/* ---- top-level hoisting (spec 4.2/4.3) ---------------------------------
 * Function signatures and the type declarations they depend on are
 * registered before statements run, so mutual recursion and forward
 * references between top-level functions resolve. Execution order is
 * unchanged: closures are still created where their declaration runs.
 * Items whose types are not resolvable yet (module-qualified names from
 * a later `use`) defer to the normal in-order pass — identical behavior
 * to before the hoist. */

static int type_ready(Sema *s, Type *t) {
  if (!t) return 1;
  switch (t->kind) {
    case TY_LIST: return type_ready(s, t->arg0);
    case TY_MAP: return type_ready(s, t->arg0) && type_ready(s, t->arg1);
    case TY_NAMED: {
      if (named_type_str(A(s), t->name)) return 1;
      const char *dot = strchr(t->name, '.');
      if (dot) {
        char modname[128];
        size_t ml = (size_t)(dot - t->name);
        if (ml >= sizeof modname) ml = sizeof modname - 1;
        memcpy(modname, t->name, ml);
        modname[ml] = 0;
        Scope *cur = s->scopes[s->n_scopes - 1];
        for (int i = 0; i < cur->n; i++)
          if (cur->binds[i].kind == SYM_MODULE &&
              strcmp(cur->binds[i].name, modname) == 0)
            return 1;
        return 0;
      }
      ModuleInfo *m = NULL;
      return find_record(s, t->name, &m) != NULL;
    }
    default: return 1;
  }
}

static int sig_types_ready(Sema *s, Node *n) {
  for (int i = 0; i < n->n_items; i++)
    if (!type_ready(s, n->items[i]->type)) return 0;
  return type_ready(s, n->ret);
}

static void hoist_top_decls(Sema *s, Node *program) {
  for (int i = 0; i < program->n_items; i++) {
    Node *n = program->items[i];
    if (n->kind == N_TYPEDECL) {
      if (n->rec || s->n_scopes != 1) continue;
      int ready = 1;
      for (int j = 0; j < n->n_items; j++)
        if (!type_ready(s, n->items[j]->type)) { ready = 0; break; }
      if (!ready) continue; /* defer: `use` or types arrive later */
      sema_stmt(s, n);
      if (!n->rec) {
        /* duplicate/error already reported: mark processed so the
         * in-order pass does not re-report. Compile has failed; the
         * shell is never emitted to the image. */
        RecordDef *dummy = arena_alloc(A(s), sizeof(RecordDef));
        dummy->name = arena_strdup(A(s), n->name);
        dummy->global_idx = -1;
        n->rec = dummy;
      }
      continue;
    }
    if (n->kind != N_FUNCDECL || n->sig || n->fi) continue;
    Scope *cur = s->scopes[s->n_scopes - 1];
    int taken = 0;
    for (int j = 0; j < cur->n; j++)
      if (strcmp(cur->binds[j].name, n->name) == 0) { taken = 1; break; }
    if (taken || !sig_types_ready(s, n)) continue; /* defer to in-order */
    n->fi = funcinfo_new(A(s));
    resolve_function_signature(s, n);
    bind_function_name(s, n);
  }
}

  int sema_analyze(SemaEnv *env, Node *program, ModuleInfo *mod,
                 const char *from_dir, int next_global) {
  Sema s;
  memset(&s, 0, sizeof s);
  s.env = env;
  s.mod = mod;
  s.from_dir = from_dir;
  s.next_global = next_global;
  vec_init(&s.used_mods);
  s.failed = env->errs->len;

  push_scope(&s, 1); /* module scope */
  push_fctx(&s, NULL, NULL, NULL, 0); /* module top: depth 0 */

/* A reused module (REPL) already owns globals: re-seed them so later
   * snippets can reference earlier declarations. */
  for (int i = 0; i < mod->n_syms; i++) {
    Sym *sy = &mod->syms[i];
    Binding *b = bind_add(&s, sy->name);
    b->name = sy->name; /* keep the existing (arena) string */
    b->kind = sy->kind;
    b->ty = sy->ty;
    b->sig = sy->sig;
    b->rec = sy->rec;
    b->is_fix = sy->is_fix;
    b->is_global = 1;
    b->func_depth = 0;
    b->slot = sy->slot;
    if (sy->kind == SYM_MODULE && sy->ty && sy->ty->mi)
      vec_push(&s.used_mods, sy->ty->mi);
  }

  hoist_top_decls(&s, program);

  for (int i = 0; i < program->n_items; i++)
    sema_stmt(&s, program->items[i]);

  mod->n_globals = s.next_global;
  program->slot = s.fstack[0]->next_slot; /* module-init frame slot count */

  pop_scope(&s);
  free(s.scopes);
  free(s.fstack);
  vec_free(&s.used_mods);
  return env->errs->len == s.failed;
}
