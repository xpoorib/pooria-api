/* Semantic queries over an analyzed CompileSession (see semquery.h).
 *
 * The walker mirrors sema's scope rules exactly:
 *   - module scope (top level): functions and types are hoisted (visible
 *     from the top of the module); use/native/let/fix bind in order
 *     (visibility starts at their declaration);
 *   - one scope per function (parameters), one per block (sema_block),
 *     one per for-loop (loop variable), one around the rescue body;
 *   - resolution is innermost-first with declaration-order gating.
 * Every identifier/member/type-name occurrence is resolved to a
 * declaration node, so definitions/references/rename are semantic —
 * never text search and never "nearest declaration". Types and
 * signatures come from sema's annotations.
 *
 * Coordinates are 0-based on output (LSP convention); compiler nodes
 * are 1-based and converted here.
 */

#include "semquery.h"

#include "json.h"
#include "lexer.h"
#include "sema.h"
#include "source.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ================= model types ======================================== */

enum {
  DK_FUNCTION, DK_NATIVE, DK_TYPE, DK_VALUE, DK_FIX,
  DK_PARAM, DK_LOOP, DK_FIELD, DK_MODULE, DK_RESCUE, DK_PRELUDE
};

typedef struct SFrame SFrame;
typedef struct SDecl SDecl;

struct SFrame {
  SFrame *parent;
  SFrame *next;             /* model-wide list (cleanup) */
  int depth;
  int start_line, end_line; /* 1-based; end_line 0 = open */
  SDecl *decls;             /* reverse bind order (last bind wins) */
};

struct SDecl {
  char *name;
  Node *node;               /* name-carrying node (N_PARAM for params and
                             * record fields, N_FORIN/N_FORRANGE for loop
                             * variables, N_ATTEMPT for rescue bindings;
                             * NULL for prelude builtins) */
  ModuleInfo *mod;          /* owning module (NULL for prelude) */
  SDecl *container;         /* enclosing function/type declaration */
  int dkind;
  int is_fix;
  int prelude_slot;         /* >= 0: prelude builtin (no source) */
  Type *ty;
  FuncSig *sig;
  RecordDef *rec;           /* DK_TYPE */
  ModuleInfo *usemod;       /* DK_MODULE */
  int ordinal;              /* stable-id ordinal within (mod, container,
                             * kind, name) */
  /* completion visibility window (1-based, inclusive) */
  int hoisted;              /* visible from the top of the scope */
  int vis_line, vis_col;
  int frame_start;
  int frame_end;            /* 0 = open */
  int depth;                /* frame depth; module scope = 0 */
  SFrame *frame;            /* owning scope (rename conflict checks) */
  SDecl *next;              /* model-wide list */
  SDecl *frame_next;        /* per-scope list */
};

typedef struct {
  Node *node;
  const char *file;         /* source name == module path key */
  const char *name;         /* borrowed name text */
  int line, col;            /* 1-based name start */
  int nbytes;               /* byte length of the name */
  SDecl *target;            /* NULL = unresolved */
  int is_decl;
  ModuleInfo *mod;
  Type *ty;                 /* expression type for member/ident nodes */
} SOcc;

typedef struct {
  CompileSession *cs;
  SDecl *decls, *decls_tail;
  SOcc *occs;
  int noccs, cap;
  SFrame *frames;           /* model-wide frame list (cleanup) */
  ModuleInfo *entry;
  SDecl *prelude[16];
  int nprelude;
  struct { RecordDef *rec; SDecl *d; } *fields;
  int nfields, capf;
  const SemqUriMap *map;
  int nmap;
} Model;

typedef struct {
  Model *m;
  ModuleInfo *mod;
  SFrame *frame;
  SDecl *fn;                /* enclosing function decl (id container) */
} W;

/* ================= small helpers ====================================== */

static void *xmalloc(size_t n) {
  void *p = malloc(n ? n : 1);
  if (!p) abort();
  return p;
}

static void *xrealloc(void *p, size_t n) {
  void *q = realloc(p, n ? n : 1);
  if (!q) abort();
  return q;
}

static char *xstrdup(const char *s) {
  size_t n = strlen(s);
  char *p = xmalloc(n + 1);
  memcpy(p, s, n + 1);
  return p;
}

/* Name start (1-based) of a name-carrying node: name_line when the
 * parser recorded the name token, else the node position. */
static void node_name_pos(Node *n, int *line, int *col) {
  if (n->name_line) {
    *line = n->name_line;
    *col = n->name_col;
  } else {
    *line = n->line;
    *col = n->col;
  }
}

static int pos_le(int l1, int c1, int l2, int c2) {
  return l1 < l2 || (l1 == l2 && c1 <= c2);
}

static int is_ident_char(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_';
}

static const char *dkind_str(int k) {
  switch (k) {
  case DK_FUNCTION: return "function";
  case DK_NATIVE: return "native";
  case DK_TYPE: return "type";
  case DK_VALUE: return "value";
  case DK_FIX: return "value";
  case DK_PARAM: return "param";
  case DK_LOOP: return "loop";
  case DK_FIELD: return "field";
  case DK_MODULE: return "module";
  case DK_RESCUE: return "rescue";
  case DK_PRELUDE: return "prelude";
  }
  return "value";
}

/* builtin type names accepted by sema's named_type_str() */
static int is_builtin_type_name(const char *n) {
  static const char *names[] = {
    "Int", "Num", "Bool", "Text", "Void", "Nil", "Any", "Func", "Error"
  };
  for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
    if (strcmp(names[i], n) == 0) return 1;
  return 0;
}

/* ================= frames & bindings ================================== */

static SFrame *frame_push(Model *m, SFrame *parent, int start_line,
                          int end_line) {
  SFrame *f = xmalloc(sizeof *f);
  f->parent = parent;
  f->next = m->frames;
  f->depth = parent ? parent->depth + 1 : 0;
  f->start_line = start_line;
  f->end_line = end_line;
  f->decls = NULL;
  m->frames = f;
  return f;
}

static int decl_ordinal(Model *m, ModuleInfo *mod, SDecl *container,
                        int dkind, const char *name) {
  int n = 0;
  for (SDecl *d = m->decls; d; d = d->next)
    if (d->mod == mod && d->container == container && d->dkind == dkind &&
        strcmp(d->name, name) == 0)
      n++;
  return n;
}

static SDecl *decl_new(Model *m, ModuleInfo *mod, SDecl *container,
                       const char *name, Node *node, int dkind) {
  SDecl *d = xmalloc(sizeof *d);
  memset(d, 0, sizeof *d);
  d->name = xstrdup(name);
  d->node = node;
  d->mod = mod;
  d->container = container;
  d->dkind = dkind;
  d->ordinal = decl_ordinal(m, mod, container, dkind, name);
  if (m->decls_tail)
    m->decls_tail->next = d;
  else
    m->decls = d;
  m->decls_tail = d;
  return d;
}

static void add_occ(W *w, Node *node, const char *name, int line, int col,
                    SDecl *target, int is_decl, Type *ty) {
  Model *m = w->m;
  if (m->noccs == m->cap) {
    m->cap = m->cap ? m->cap * 2 : 64;
    m->occs = xrealloc(m->occs, (size_t)m->cap * sizeof(SOcc));
  }
  SOcc *o = &m->occs[m->noccs++];
  o->node = node;
  o->file = node && node->file ? node->file
                              : (w->mod && w->mod->path ? w->mod->path : "");
  o->name = name;
  o->line = line;
  o->col = col;
  o->nbytes = (int)strlen(name);
  o->target = target;
  o->is_decl = is_decl;
  o->mod = w->mod;
  o->ty = ty;
}

/* Bind a declaration into the current frame and record its declaration
 * occurrence. */
static SDecl *bind_decl(W *w, const char *name, Node *node, int dkind,
                        int hoisted, int vis_line, int vis_col) {
  SDecl *d = decl_new(w->m, w->mod, w->fn, name, node, dkind);
  d->frame = w->frame;
  d->depth = w->frame->depth;
  d->frame_start = w->frame->start_line;
  d->frame_end = w->frame->end_line;
  d->hoisted = hoisted;
  d->vis_line = hoisted ? 1 : vis_line;
  d->vis_col = hoisted ? 1 : vis_col;
  d->frame_next = w->frame->decls;
  w->frame->decls = d;
  int nl, nc;
  node_name_pos(node, &nl, &nc);
  add_occ(w, node, name, nl, nc, d, 1, NULL);
  return d;
}

/* Innermost-first scope lookup with declaration-order gating (mirrors
 * sema: later bindings shadow earlier ones; a binding is invisible
 * before its declaration unless hoisted). */
static SDecl *resolve(W *w, const char *name, int line, int col) {
  for (SFrame *f = w->frame; f; f = f->parent)
    for (SDecl *d = f->decls; d; d = d->frame_next)
      if (strcmp(d->name, name) == 0 &&
          (d->hoisted || pos_le(d->vis_line, d->vis_col, line, col)))
        return d;
  return NULL;
}

static SDecl *prelude_decl(Model *m, const char *name, int slot) {
  for (int i = 0; i < m->nprelude; i++)
    if (m->prelude[i]->prelude_slot == slot) return m->prelude[i];
  SDecl *d = decl_new(m, NULL, NULL, name, NULL, DK_PRELUDE);
  d->prelude_slot = slot;
  if (m->nprelude < 16) m->prelude[m->nprelude++] = d;
  return d;
}

/* Resolve a member name against a receiver type. */
static SDecl *member_target(W *w, Type *recv, const char *name) {
  if (!recv || !name) return NULL;
  if (recv->kind == TY_MODULE && recv->mi) {
    for (SDecl *d = w->m->decls; d; d = d->next)
      if (d->mod == recv->mi && d->depth == 0 && d->dkind != DK_FIELD &&
          strcmp(d->name, name) == 0)
        return d;
    return NULL;
  }
  if (recv->kind == TY_RECORD && recv->rec) {
    for (int i = 0; i < w->m->nfields; i++)
      if (w->m->fields[i].rec == recv->rec &&
          strcmp(w->m->fields[i].d->name, name) == 0)
        return w->m->fields[i].d;
    return NULL;
  }
  return NULL;
}

/* ================= walker ============================================= */

static void walk_stmt(W *w, Node *n, int inherited_end);
static void walk_expr(W *w, Node *e);

static int end_of(Node *n, int inherited) {
  return n && n->end_line ? n->end_line : inherited;
}

static void walk_block(W *w, Node *blk, int start_line, int end_line) {
  if (!blk) return;
  SFrame *save = w->frame;
  w->frame = frame_push(w->m, save, start_line, end_line);
  for (int i = 0; i < blk->n_items; i++)
    walk_stmt(w, blk->items[i], end_line);
  w->frame = save;
}

/* Bind the parameters of a function-like node into the current frame. */
static void bind_params(W *w, Node *n) {
  for (int i = 0; i < n->n_items; i++) {
    Node *p = n->items[i];
    if (!p || !p->name) continue;
    SDecl *pd = bind_decl(w, p->name, p, DK_PARAM, 0, 1, 1);
    pd->ty = p->type;
  }
}

static void walk_stmt(W *w, Node *n, int inherited_end) {
  if (!n) return;
  int end = end_of(n, inherited_end);
  switch (n->kind) {
  case N_USE:
  case N_TYPEDECL:
    break; /* module scope: bound in the hoist pass */
  case N_NATIVEDECL:
    if (w->frame->depth > 0) {
      int nl, nc;
      node_name_pos(n, &nl, &nc);
      SDecl *d = bind_decl(w, n->name, n, DK_NATIVE, 0, nl, nc);
      d->sig = n->sig;
      d->ty = n->type;
    }
    break;
  case N_FUNCDECL: {
    SDecl *d = NULL;
    if (w->frame->depth > 0) {
      /* nested declaration: sema binds it at visitation */
      int nl, nc;
      node_name_pos(n, &nl, &nc);
      d = bind_decl(w, n->name, n, DK_FUNCTION, 0, nl, nc);
      d->sig = n->sig;
      d->ty = n->type;
    } else {
      /* hoisted: the hoist pass already bound it */
      for (SDecl *x = w->frame->decls; x; x = x->frame_next)
        if (x->node == n) { d = x; break; }
    }
    if (!d) break;
    SDecl *save_fn = w->fn;
    w->fn = d;
    SFrame *save = w->frame;
    w->frame = frame_push(w->m, save, n->line, end);
    bind_params(w, n);
    walk_block(w, n->a, n->line, end); /* body scope */
    w->frame = save;
    w->fn = save_fn;
    break;
  }
  case N_LET:
  case N_FIX: {
    walk_expr(w, n->a); /* initializer first: the name is not in scope */
    if (w->frame->depth > 0) {
      int nl, nc;
      node_name_pos(n, &nl, &nc);
      SDecl *d = bind_decl(w, n->name, n,
                           n->kind == N_FIX ? DK_FIX : DK_VALUE, 0, nl, nc);
      d->ty = n->type;
      d->is_fix = n->kind == N_FIX;
    }
    break;
  }
  case N_SET:
    walk_expr(w, n->a);
    walk_expr(w, n->b);
    break;
  case N_EXPRSTMT:
    walk_expr(w, n->a);
    break;
  case N_IF:
    walk_expr(w, n->a);
    walk_block(w, n->b, n->line, end);
    if (n->c) {
      if (n->c->kind == N_IF)
        walk_stmt(w, n->c, end); /* else-if chain shares one 'end' */
      else
        walk_block(w, n->c, n->line, end);
    }
    break;
  case N_WHILE:
    walk_expr(w, n->a);
    walk_block(w, n->b, n->line, end);
    break;
  case N_FORIN: {
    walk_expr(w, n->a); /* iterable first: the name is not in scope */
    SFrame *save = w->frame;
    w->frame = frame_push(w->m, save, n->line, end);
    if (n->name) {
      int nl, nc;
      node_name_pos(n, &nl, &nc);
      SDecl *d = bind_decl(w, n->name, n, DK_LOOP, 0, nl, nc);
      d->ty = n->type;
    }
    walk_block(w, n->b, n->line, end);
    w->frame = save;
    break;
  }
  case N_FORRANGE: {
    walk_expr(w, n->a);
    walk_expr(w, n->b);
    walk_expr(w, n->c);
    SFrame *save = w->frame;
    w->frame = frame_push(w->m, save, n->line, end);
    if (n->name) {
      int nl, nc;
      node_name_pos(n, &nl, &nc);
      SDecl *d = bind_decl(w, n->name, n, DK_LOOP, 0, nl, nc);
      d->ty = n->type;
    }
    walk_block(w, n->d, n->line, end);
    w->frame = save;
    break;
  }
  case N_RETURN:
  case N_RAISE:
    walk_expr(w, n->a);
    break;
  case N_BREAK:
  case N_CONTINUE:
    break;
  case N_ATTEMPT:
    walk_block(w, n->a, n->line, end); /* try body */
    {
      SFrame *save = w->frame;
      w->frame = frame_push(w->m, save, n->line, end);
      if (n->name) {
        int nl, nc;
        node_name_pos(n, &nl, &nc);
        SDecl *d = bind_decl(w, n->name, n, DK_RESCUE, 0, nl, nc);
        d->ty = n->type; /* Error */
      }
      walk_block(w, n->d, n->line, end); /* rescue body */
      w->frame = save;
    }
    break;
  case N_BLOCK:
    walk_block(w, n, n->line, end);
    break;
  default:
    break;
  }
}

static void walk_expr(W *w, Node *e) {
  if (!e) return;
  switch (e->kind) {
  case N_IDENT: {
    int nl, nc;
    node_name_pos(e, &nl, &nc);
    SDecl *d = resolve(w, e->name, nl, nc);
    if (!d) {
      int ps = prelude_slot(e->name);
      if (ps >= 0) d = prelude_decl(w->m, e->name, ps);
    }
    add_occ(w, e, e->name, nl, nc, d, 0, e->type);
    break;
  }
  case N_MEMBER: {
    walk_expr(w, e->a);
    int nl, nc;
    node_name_pos(e, &nl, &nc);
    SDecl *d = member_target(w, e->a ? e->a->type : NULL, e->name);
    add_occ(w, e, e->name, nl, nc, d, 0, e->type);
    break;
  }
  case N_CALL:
    walk_expr(w, e->a);
    for (int i = 0; i < e->n_items; i++)
      walk_expr(w, e->items[i]);
    break;
  case N_INDEX:
    walk_expr(w, e->a);
    walk_expr(w, e->b);
    break;
  case N_UNARY:
    walk_expr(w, e->a);
    break;
  case N_BINARY:
    walk_expr(w, e->a);
    walk_expr(w, e->b);
    break;
  case N_WIDEN:
    walk_expr(w, e->a);
    break;
  case N_LISTLIT:
    for (int i = 0; i < e->n_items; i++)
      walk_expr(w, e->items[i]);
    break;
  case N_MAPLIT:
    for (int i = 0; i < e->n_items; i++) {
      walk_expr(w, e->items[i]);
      walk_expr(w, e->items2 ? e->items2[i] : NULL);
    }
    break;
  case N_RECLIT: {
    int nl, nc;
    node_name_pos(e, &nl, &nc);
    SDecl *d = resolve(w, e->name, nl, nc);
    add_occ(w, e, e->name, nl, nc, d, 0, e->type);
    for (int i = 0; i < e->n_items; i++)
      walk_expr(w, e->items[i]);
    break;
  }
  case N_FUNCEXPR: {
    SFrame *save = w->frame;
    w->frame = frame_push(w->m, save, e->line,
                          e->end_line ? e->end_line : save->end_line);
    bind_params(w, e);
    walk_block(w, e->a, e->line, w->frame->end_line);
    w->frame = save;
    break;
  }
  default:
    break;
  }
}

/* Phase 1 of a module: bind its top-level declarations (mirrors sema's
 * hoist_top_decls plus in-order names with visibility gated at their
 * declaration). Runs for EVERY module before any occurrence pass so
 * cross-module member lookups can resolve. Returns the module frame. */
static SFrame *hoist_module(Model *m, ModuleInfo *mod) {
  if (!mod || !mod->program) return NULL;
  W w;
  w.m = m;
  w.mod = mod;
  w.fn = NULL;
  w.frame = frame_push(m, NULL, 1, 0);
  Node *prog = mod->program;

  /* hoist pass */
  for (int i = 0; i < prog->n_items; i++) {
    Node *n = prog->items[i];
    if (!n || !n->name) continue;
    switch (n->kind) {
    case N_FUNCDECL: {
      SDecl *d = bind_decl(&w, n->name, n, DK_FUNCTION, 1, 1, 1);
      d->sig = n->sig;
      d->ty = n->type;
      break;
    }
    case N_NATIVEDECL: {
      int nl, nc;
      node_name_pos(n, &nl, &nc);
      SDecl *d = bind_decl(&w, n->name, n, DK_NATIVE, 0, nl, nc);
      d->sig = n->sig;
      d->ty = n->type;
      break;
    }
    case N_TYPEDECL: {
      SDecl *d = bind_decl(&w, n->name, n, DK_TYPE, 1, 1, 1);
      d->rec = n->rec;
      for (int j = 0; j < n->n_items; j++) {
        Node *p = n->items[j];
        if (!p || !p->name) continue;
        SDecl *fd = decl_new(m, mod, d, p->name, p, DK_FIELD);
        fd->ty = p->type;
        if (m->nfields == m->capf) {
          m->capf = m->capf ? m->capf * 2 : 16;
          m->fields = xrealloc(m->fields,
                               (size_t)m->capf * sizeof *m->fields);
        }
        m->fields[m->nfields].rec = n->rec;
        m->fields[m->nfields].d = fd;
        m->nfields++;
        int nl, nc;
        node_name_pos(p, &nl, &nc);
        add_occ(&w, p, p->name, nl, nc, fd, 1, p->type);
      }
      break;
    }
    case N_USE: {
      const char *uname = n->name ? n->name
                                  : (n->mod ? n->mod->name : NULL);
      if (!uname) break;
      int nl, nc;
      node_name_pos(n, &nl, &nc);
      SDecl *d = bind_decl(&w, uname, n, DK_MODULE, 0, nl, nc);
      d->usemod = n->mod;
      break;
    }
    case N_LET:
    case N_FIX: {
      int nl, nc;
      node_name_pos(n, &nl, &nc);
      SDecl *d = bind_decl(&w, n->name, n,
                           n->kind == N_FIX ? DK_FIX : DK_VALUE, 0, nl, nc);
      d->ty = n->type;
      d->is_fix = n->kind == N_FIX;
      break;
    }
    default:
      break;
    }
  }
  return w.frame;
}

/* Phase 2: statement occurrences + type annotations. */
static void walk_module(Model *m, ModuleInfo *mod, SFrame *frame) {
  if (!mod || !mod->program || !frame) return;
  W w;
  w.m = m;
  w.mod = mod;
  w.fn = NULL;
  w.frame = frame;
  Node *prog = mod->program;

  for (int i = 0; i < prog->n_items; i++)
    walk_stmt(&w, prog->items[i], 0);

  /* annotation type-name occurrences (exact token positions) */
  for (int i = 0; i < mod->n_type_refs; i++) {
    TypeRef *tr = &mod->type_refs[i];
    SDecl *d = resolve(&w, tr->name, tr->line, tr->col);
    SDecl *t = (d && d->dkind == DK_TYPE) ? d : NULL;
    add_occ(&w, NULL, tr->name, tr->line, tr->col, t, 0, NULL);
  }
}

/* ================= model build / free ================================= */

static Model *model_build(CompileSession *cs, const char *entry_path,
                          const SemqUriMap *map, int nmap) {
  Model *m = xmalloc(sizeof *m);
  memset(m, 0, sizeof *m);
  m->cs = cs;
  m->map = map;
  m->nmap = nmap;
  for (int i = 0; i < cs->modules.len; i++) {
    ModuleInfo *mod = cs->modules.items[i];
    if (entry_path && mod->path && strcmp(mod->path, entry_path) == 0)
      m->entry = mod;
  }
  /* entry first, then the rest; every module's declarations are bound
   * before any occurrence pass so member targets resolve across files */
  ModuleInfo *mods[512];
  SFrame *frames[512];
  int nmods = 0;
  if (m->entry && nmods < 512) mods[nmods++] = m->entry;
  for (int i = 0; i < cs->modules.len && nmods < 512; i++) {
    ModuleInfo *mod = cs->modules.items[i];
    if (mod != m->entry) mods[nmods++] = mod;
  }
  for (int i = 0; i < nmods; i++) frames[i] = hoist_module(m, mods[i]);
  for (int i = 0; i < nmods; i++) walk_module(m, mods[i], frames[i]);
  return m;
}

static void model_free(Model *m) {
  SDecl *d = m->decls;
  while (d) {
    SDecl *next = d->next;
    free(d->name);
    free(d);
    d = next;
  }
  SFrame *f = m->frames;
  while (f) {
    SFrame *next = f->next;
    free(f);
    f = next;
  }
  free(m->fields);
  free(m->occs);
  free(m);
}

/* ================= serialization helpers ============================= */

static const char *uri_for(Model *m, const char *path) {
  if (path)
    for (int i = 0; i < m->nmap; i++)
      if (m->map[i].path && strcmp(m->map[i].path, path) == 0)
        return m->map[i].uri;
  return path ? path : "";
}

/* stable id: <uri>#<container>#<kind>#<name>#<ordinal> */
static char *decl_id(Model *m, SDecl *d) {
  char container[256];
  container[0] = 0;
  if (d->container) {
    const char *names[16];
    int n = 0;
    for (SDecl *c = d->container; c && n < 16; c = c->container) {
      names[n++] = c->name;
    }
    int off = 0;
    for (int i = n - 1; i >= 0 && off < 200; i--)
      off += snprintf(container + off, sizeof container - (size_t)off,
                      "%s%s", i == n - 1 ? "" : ".", names[i]);
  }
  const char *uri = d->mod ? uri_for(m, d->mod->path) : "pooria:prelude";
  size_t sz = strlen(uri) + strlen(container) + strlen(d->name) + 40;
  char *id = xmalloc(sz);
  snprintf(id, sz, "%s#%s#%s#%s#%d", uri, container, dkind_str(d->dkind),
           d->name, d->ordinal);
  return id;
}

static const char *ty_text(CompileSession *cs, Type *t) {
  return t ? type_to_string(&cs->a, t) : NULL;
}

/* Human-readable signature text (v1 "signature"/"detail" content). */
static char *sig_text(CompileSession *cs, SDecl *d) {
  if (!d) return NULL;
  if ((d->dkind == DK_FUNCTION || d->dkind == DK_NATIVE) && d->sig) {
    size_t sz = strlen(d->name) + 64;
    for (int i = 0; i < d->sig->nparams; i++) {
      const char *t = ty_text(cs, d->sig->ptypes[i]);
      sz += t ? strlen(t) : 3;
      if (d->node && d->node->items && i < d->node->n_items &&
          d->node->items[i] && d->node->items[i]->name)
        sz += strlen(d->node->items[i]->name);
      sz += 8;
    }
    const char *ret = ty_text(cs, d->sig->ret);
    sz += ret ? strlen(ret) : 3;
    char *out = xmalloc(sz);
    int off = snprintf(out, sz, "%s(", d->name);
    for (int i = 0; i < d->sig->nparams; i++) {
      const char *pn = NULL;
      if (d->node && d->node->items && i < d->node->n_items &&
          d->node->items[i] && d->node->items[i]->name)
        pn = d->node->items[i]->name;
      const char *pt = ty_text(cs, d->sig->ptypes[i]);
      off += snprintf(out + off, sz - (size_t)off, "%s%s%s%s", i ? ", " : "",
                      pn ? pn : "", pn ? " as " : "", pt ? pt : "Any");
    }
    snprintf(out + off, sz - (size_t)off, ") as %s", ret ? ret : "Void");
    return out;
  }
  if (d->dkind == DK_TYPE && d->node) {
    size_t sz = strlen(d->name) + 64;
    for (int i = 0; i < d->node->n_items; i++) {
      Node *p = d->node->items[i];
      if (!p) continue;
      const char *t = ty_text(cs, p->type);
      sz += (p->name ? strlen(p->name) : 0) + (t ? strlen(t) : 3) + 10;
    }
    char *out = xmalloc(sz);
    int off = snprintf(out, sz, "type %s {", d->name);
    for (int i = 0; i < d->node->n_items; i++) {
      Node *p = d->node->items[i];
      if (!p || !p->name) continue;
      const char *t = ty_text(cs, p->type);
      off += snprintf(out + off, sz - (size_t)off, "%s%s as %s",
                      i ? ", " : " ", p->name, t ? t : "Any");
    }
    snprintf(out + off, sz - (size_t)off, " }");
    return out;
  }
  if ((d->dkind == DK_VALUE || d->dkind == DK_FIX || d->dkind == DK_PARAM ||
       d->dkind == DK_LOOP || d->dkind == DK_RESCUE || d->dkind == DK_FIELD) &&
      d->ty) {
    const char *t = ty_text(cs, d->ty);
    size_t sz = strlen(d->name) + (t ? strlen(t) : 3) + 16;
    char *out = xmalloc(sz);
    snprintf(out, sz, "%s as %s", d->name, t ? t : "Any");
    return out;
  }
  if (d->dkind == DK_MODULE && d->usemod) {
    size_t sz = strlen(d->name) + 24;
    char *out = xmalloc(sz);
    snprintf(out, sz, "module %s", d->name);
    return out;
  }
  return NULL;
}

static Source *find_source(CompileSession *cs, const char *file) {
  if (!file) return NULL;
  for (int i = 0; i < cs->sources.len; i++) {
    Source *s = cs->sources.items[i];
    if (s->name && strcmp(s->name, file) == 0) return s;
  }
  return NULL;
}

/* Contiguous '#' comment block directly above `line` (1-based). */
static char *doc_above(CompileSession *cs, const char *file, int line) {
  Source *src = find_source(cs, file);
  if (!src || !src->text || line <= 1) return NULL;
  int cap = line + 1;
  size_t *starts = xmalloc(sizeof(size_t) * (size_t)cap);
  int nlines = 1;
  starts[0] = 0;
  for (size_t i = 0; i < src->len && nlines < cap; i++)
    if (src->text[i] == '\n') starts[nlines++] = i + 1;
  if (line > nlines) {
    free(starts);
    return NULL;
  }
  char *parts[64];
  int np = 0;
  for (int l = line - 1; l >= 1 && np < 64; l--) {
    size_t s = starts[l - 1];
    size_t e = (l < nlines) ? starts[l] : src->len;
    const char *p = src->text + s;
    const char *pe = src->text + e;
    while (p < pe && (*p == ' ' || *p == '\t')) p++;
    if (p >= pe || *p != '#') break;
    p++;
    if (p < pe && *p == ' ') p++;
    const char *q = pe;
    while (q > p && (q[-1] == '\n' || q[-1] == '\r')) q--;
    size_t ln = (size_t)(q - p);
    char *one = xmalloc(ln + 1);
    memcpy(one, p, ln);
    one[ln] = 0;
    parts[np++] = one;
  }
  free(starts);
  if (!np) return NULL;
  size_t total = 1;
  for (int i = 0; i < np; i++) total += strlen(parts[i]) + 1;
  char *out = xmalloc(total);
  out[0] = 0;
  for (int i = np - 1; i >= 0; i--) {
    strcat(out, parts[i]);
    if (i > 0) strcat(out, "\n");
    free(parts[i]);
  }
  return out;
}

/* Tightest name span containing the 1-based cursor in `file`. */
static SOcc *occ_at(Model *m, const char *file, int line, int col) {
  SOcc *best = NULL;
  for (int i = 0; i < m->noccs; i++) {
    SOcc *o = &m->occs[i];
    if (file && strcmp(o->file, file) != 0) continue;
    if (o->line != line) continue;
    if (col >= o->col && col <= o->col + o->nbytes) {
      if (!best || o->nbytes < best->nbytes) best = o;
    }
  }
  return best;
}

/* Word under the 1-based cursor (for positions with no occurrence,
 * e.g. keywords). Returns 0 when the cursor is not on a word. */
static int word_at_cursor(CompileSession *cs, const char *file, int line1,
                          int col1, char *out, int outsz, int *wl, int *wc) {
  Source *src = find_source(cs, file);
  if (!src || !src->text) return 0;
  size_t s = 0;
  int cur = 1;
  while (cur < line1 && s < src->len) {
    if (src->text[s] == '\n') cur++;
    s++;
  }
  if (cur != line1) return 0;
  size_t e = s;
  while (e < src->len && src->text[e] != '\n') e++;
  int c0 = col1 - 1; /* 0-based column on this line */
  if (c0 < 0 || (size_t)c0 > e - s) return 0;
  size_t i = (size_t)c0;
  size_t n_line = e - s;
  if (i < n_line && !is_ident_char(src->text[s + i])) {
    /* cursor on a separator: fall back to the word just before it */
    if (i == 0 || !is_ident_char(src->text[s + i - 1])) return 0;
    i--;
  }
  if (i >= n_line) {
    if (i == 0 || !is_ident_char(src->text[s + i - 1])) return 0;
    i--;
  }
  size_t lo = i, hi = i;
  while (lo > 0 && is_ident_char(src->text[s + lo - 1])) lo--;
  while (hi + 1 < n_line && is_ident_char(src->text[s + hi + 1])) hi++;
  size_t n = hi - lo + 1;
  if ((int)n >= outsz) n = (size_t)outsz - 1;
  memcpy(out, src->text + s + lo, n);
  out[n] = 0;
  *wl = line1;
  *wc = (int)lo + 1;
  return 1;
}

/* Visibility check for completion / window-based resolution. */
static int visible_at(SDecl *d, int line1, int col1) {
  if (d->depth == 0)
    return d->hoisted || pos_le(d->vis_line, d->vis_col, line1, col1);
  if (line1 < d->frame_start) return 0;
  if (d->frame_end && line1 > d->frame_end) return 0;
  return d->hoisted || pos_le(d->vis_line, d->vis_col, line1, col1);
}

/* Window-based name resolution (query-time fallback for positions that
 * have no AST occurrence). Semantic: scope windows + declaration
 * visibility, innermost (deepest) declaration wins. */
static SDecl *resolve_at_cursor(Model *m, const char *name, int line1,
                                int col1) {
  SDecl *best = NULL;
  for (SDecl *d = m->decls; d; d = d->next) {
    if (d->mod != m->entry) continue;
    if (strcmp(d->name, name) != 0) continue;
    if (!visible_at(d, line1, col1)) continue;
    if (!best || d->depth > best->depth ||
        (d->depth == best->depth && pos_le(best->vis_line, best->vis_col,
                                           d->vis_line, d->vis_col)))
      best = d;
  }
  return best;
}

/* ================= JSON helpers ====================================== */

static void add_range(Json *o, int line0, int sc0, int ec0) {
  Json *r = json_new(JSON_OBJ);
  Json *s = json_new(JSON_OBJ);
  json_obj_set(s, "line", json_num(line0));
  json_obj_set(s, "col", json_num(sc0));
  Json *e = json_new(JSON_OBJ);
  json_obj_set(e, "line", json_num(line0));
  json_obj_set(e, "col", json_num(ec0));
  json_obj_set(r, "start", s);
  json_obj_set(r, "end", e);
  json_obj_set(o, "range", r);
}

/* Declaration info shared by hover/definition payloads. */
static void decl_payload(Model *m, SDecl *d, Json *o) {
  json_obj_set(o, "kind", json_str(dkind_str(d->dkind)));
  char *id = decl_id(m, d);
  json_obj_set(o, "id", json_str(id));
  free(id);
  if (d->mod && d->mod->path)
    json_obj_set(o, "uri", json_str(uri_for(m, d->mod->path)));
  if (d->node) {
    int nl, nc;
    node_name_pos(d->node, &nl, &nc);
    json_obj_set(o, "line", json_num(nl - 1));
    json_obj_set(o, "col", json_num(nc - 1));
    add_range(o, nl - 1, nc - 1, nc - 1 + (int)strlen(d->name));
    char *doc = doc_above(m->cs, d->node->file, nl);
    if (doc) {
      json_obj_set(o, "documentation", json_str(doc));
      free(doc);
    }
  }
  if (d->ty) {
    const char *t = ty_text(m->cs, d->ty);
    if (t) json_obj_set(o, "type", json_str(t));
  }
  char *sig = sig_text(m->cs, d);
  if (sig) {
    json_obj_set(o, "signature", json_str(sig));
    free(sig);
  }
  if (d->mod && d->mod->name)
    json_obj_set(o, "module", json_str(d->mod->name));
}

/* ================= queries ============================================ */

static Json *query_model(Model *m) {
  /* entry-module top-level declarations, sorted by position */
  SDecl *list = NULL;
  int n = 0;
  for (SDecl *d = m->decls; d; d = d->next) {
    if (d->mod != m->entry || d->depth != 0) continue;
    if (d->dkind != DK_FUNCTION && d->dkind != DK_NATIVE &&
        d->dkind != DK_TYPE && d->dkind != DK_VALUE && d->dkind != DK_FIX)
      continue;
    n++;
    list = list; /* count only */
  }
  SDecl **arr = xmalloc(sizeof(SDecl *) * (size_t)(n ? n : 1));
  int k = 0;
  for (SDecl *d = m->decls; d; d = d->next) {
    if (d->mod != m->entry || d->depth != 0) continue;
    if (d->dkind != DK_FUNCTION && d->dkind != DK_NATIVE &&
        d->dkind != DK_TYPE && d->dkind != DK_VALUE && d->dkind != DK_FIX)
      continue;
    arr[k++] = d;
  }
  /* insertion sort by name position */
  for (int i = 1; i < k; i++) {
    SDecl *x = arr[i];
    int xl, xc;
    node_name_pos(x->node, &xl, &xc);
    int j = i - 1;
    while (j >= 0) {
      int yl, yc;
      node_name_pos(arr[j]->node, &yl, &yc);
      if (yl < xl || (yl == xl && yc <= xc)) break;
      arr[j + 1] = arr[j];
      j--;
    }
    arr[j + 1] = x;
  }

  Json *syms = json_new(JSON_ARR);
  for (int i = 0; i < k; i++) {
    SDecl *d = arr[i];
    Json *o = json_new(JSON_OBJ);
    int nl, nc;
    node_name_pos(d->node, &nl, &nc);
    json_obj_set(o, "name", json_str(d->name));
    json_obj_set(o, "kind", json_str(dkind_str(d->dkind)));
    char *id = decl_id(m, d);
    json_obj_set(o, "id", json_str(id));
    free(id);
    json_obj_set(o, "line", json_num(nl - 1));
    json_obj_set(o, "col", json_num(nc - 1));
    add_range(o, nl - 1, nc - 1, nc - 1 + (int)strlen(d->name));
    /* v1 indent: leading spaces of the declaration line */
    int indent = 0;
    Source *src = find_source(m->cs, d->node->file);
    if (src && src->text) {
      size_t s = 0;
      int cur = 1;
      while (cur < nl && s < src->len) {
        if (src->text[s] == '\n') cur++;
        s++;
      }
      while (s + (size_t)indent < src->len && src->text[s + indent] == ' ')
        indent++;
    }
    json_obj_set(o, "indent", json_num(indent));
    char *sig = sig_text(m->cs, d);
    if (sig) {
      json_obj_set(o, "detail", json_str(sig));
      json_obj_set(o, "signature", json_str(sig));
      free(sig);
    } else if (d->ty) {
      const char *t = ty_text(m->cs, d->ty);
      if (t) {
        json_obj_set(o, "detail", json_str(t));
        json_obj_set(o, "type", json_str(t));
      }
    }
    if (d->ty && d->dkind != DK_TYPE) {
      const char *t = ty_text(m->cs, d->ty);
      if (t && !json_obj_has(o, "type")) json_obj_set(o, "type", json_str(t));
    }
    char *doc = doc_above(m->cs, d->node->file, nl);
    if (doc) {
      json_obj_set(o, "documentation", json_str(doc));
      free(doc);
    }
    if (d->mod && d->mod->name)
      json_obj_set(o, "module", json_str(d->mod->name));
    if (d->mod && d->mod->path)
      json_obj_set(o, "uri", json_str(uri_for(m, d->mod->path)));
    json_arr_push(syms, o);
  }
  free(arr);

  Json *p = json_new(JSON_OBJ);
  json_obj_set(p, "symbols", syms);
  json_obj_set(p, "count", json_num(k));
  return p;
}

static void completion_item(Model *m, SDecl *d, const char *label,
                            Json *arr) {
  Json *o = json_new(JSON_OBJ);
  json_obj_set(o, "label", json_str(label ? label : d->name));
  json_obj_set(o, "kind", json_str(dkind_str(d->dkind)));
  char *sig = sig_text(m->cs, d);
  if (sig) {
    json_obj_set(o, "detail", json_str(sig));
    json_obj_set(o, "signature", json_str(sig));
    free(sig);
  } else if (d->ty) {
    const char *t = ty_text(m->cs, d->ty);
    if (t) json_obj_set(o, "detail", json_str(t));
  }
  if (d->ty) {
    const char *t = ty_text(m->cs, d->ty);
    if (t) json_obj_set(o, "type", json_str(t));
  }
  if (d->node) {
    int nl, nc;
    node_name_pos(d->node, &nl, &nc);
    char *doc = doc_above(m->cs, d->node->file, nl);
    if (doc) {
      json_obj_set(o, "documentation", json_str(doc));
      free(doc);
    }
  }
  if (d->mod && d->mod->name)
    json_obj_set(o, "module", json_str(d->mod->name));
  char *id = decl_id(m, d);
  json_obj_set(o, "id", json_str(id));
  free(id);
  json_arr_push(arr, o);
}

static int icontains(const char *hay, const char *needle) {
  if (!needle || !*needle) return 1;
  size_t nl = strlen(needle);
  for (const char *p = hay; *p; p++) {
    size_t i = 0;
    while (i < nl && p[i] &&
           (p[i] | 32) == (needle[i] | 32))
      i++;
    if (i == nl) return 1;
  }
  return 0;
}

/* line text of `file` (1-based line): returns malloc'd slice. */
static char *line_text(CompileSession *cs, const char *file, int line1) {
  Source *src = find_source(cs, file);
  if (!src || !src->text) return NULL;
  size_t s = 0;
  int cur = 1;
  while (cur < line1 && s < src->len) {
    if (src->text[s] == '\n') cur++;
    s++;
  }
  if (cur != line1) return NULL;
  size_t e = s;
  while (e < src->len && src->text[e] != '\n') e++;
  char *out = xmalloc(e - s + 1);
  memcpy(out, src->text + s, e - s);
  out[e - s] = 0;
  return out;
}

static Json *query_completion(Model *m, int line0, int col0,
                              const char *prefix) {
  int line1 = line0 + 1, col1 = col0 + 1;
  int plen = prefix ? (int)strlen(prefix) : 0;
  const char *entry_path = m->entry && m->entry->path ? m->entry->path : "";
  char *lt = line_text(m->cs, entry_path, line1);

  /* member context: `recv.` immediately before the prefix */
  int member = 0;
  int dot0 = -1;
  if (lt && col0 - plen - 1 >= 0) {
    int dpos = col0 - plen - 1; /* 0-based column of the dot */
    if ((size_t)dpos < strlen(lt) && lt[dpos] == '.' && dpos > 0 &&
        (is_ident_char(lt[dpos - 1]) || lt[dpos - 1] == ']')) {
      member = 1;
      dot0 = dpos;
    }
  }

  Json *items = json_new(JSON_ARR);
  Json *p = json_new(JSON_OBJ);

  if (member) {
    /* find the receiver occurrence ending right before the dot */
    SOcc *recv = NULL;
    for (int i = 0; i < m->noccs; i++) {
      SOcc *o = &m->occs[i];
      if (strcmp(o->file, entry_path) != 0) continue;
      if (o->line != line1) continue;
      if ((o->col - 1) + o->nbytes == dot0) {
        if (!recv || o->nbytes > recv->nbytes) recv = o;
      }
    }
    ModuleInfo *mi = NULL;
    RecordDef *rec = NULL;
    Type *recv_ty = NULL;
    if (recv) {
      recv_ty = recv->ty;
      if (recv->target && recv->target->usemod) {
        mi = recv->target->usemod;
        recv_ty = NULL;
      }
    } else if (lt) {
      /* parse recovery lost the node: recover the receiver word and
       * resolve it semantically through scope windows */
      int end0 = dot0 - 1;
      while (end0 >= 0 && is_ident_char(lt[end0])) end0--;
      if (end0 + 1 < dot0) {
        char rword[128];
        size_t n = (size_t)(dot0 - 1 - end0);
        if (n > 127) n = 127;
        memcpy(rword, lt + end0 + 1, n);
        rword[n] = 0;
        SDecl *rd = resolve_at_cursor(m, rword, line1, col1);
        if (rd && rd->usemod) {
          mi = rd->usemod;
        } else if (rd) {
          recv_ty = rd->ty;
        }
      }
    }
    if (!mi && recv_ty && recv_ty->kind == TY_MODULE) {
      mi = recv_ty->mi;
      recv_ty = NULL;
    }
    if (!mi && recv_ty && recv_ty->kind == TY_RECORD) {
      rec = recv_ty->rec;
      recv_ty = NULL;
    }
    if (mi) {
      for (SDecl *d = m->decls; d; d = d->next) {
        if (d->mod != mi || d->depth != 0 || d->dkind == DK_FIELD) continue;
        if (prefix && !icontains(d->name, prefix)) continue;
        completion_item(m, d, d->name, items);
      }
    } else if (rec) {
      for (int i = 0; i < m->nfields; i++) {
        SDecl *d = m->fields[i].d;
        if (m->fields[i].rec != rec) continue;
        if (prefix && !icontains(d->name, prefix)) continue;
        completion_item(m, d, d->name, items);
      }
    } else if (recv_ty && recv_ty->kind == TY_ERROR) {
      /* Error members are built into the runtime */
      static const char *err_members[] = {"message", "kind"};
      for (int i = 0; i < 2; i++) {
        if (prefix && !icontains(err_members[i], prefix)) continue;
        Json *o = json_new(JSON_OBJ);
        json_obj_set(o, "label", json_str(err_members[i]));
        json_obj_set(o, "kind", json_str("field"));
        json_obj_set(o, "detail", json_str(i == 0 ? "Text" : "Text"));
        json_arr_push(items, o);
      }
    }
    /* dynamic receivers (Any): no members — documented limitation */
    json_obj_set(p, "scope", json_str("member"));
  } else {
    /* default completion: declarations visible at the cursor */
    SDecl *kept[256];
    int nkept = 0;
    for (SDecl *d = m->decls; d; d = d->next) {
      if (d->mod != m->entry || d->dkind == DK_FIELD ||
          d->dkind == DK_PRELUDE)
        continue;
      if (!visible_at(d, line1, col1)) continue;
      if (prefix && !icontains(d->name, prefix)) continue;
      /* dedup by name: innermost (deepest) declaration wins */
      int dup = -1;
      for (int i = 0; i < nkept; i++)
        if (strcmp(kept[i]->name, d->name) == 0) { dup = i; break; }
      if (dup >= 0) {
        if (d->depth > kept[dup]->depth ||
            (d->depth == kept[dup]->depth &&
             pos_le(kept[dup]->vis_line, kept[dup]->vis_col,
                    d->vis_line, d->vis_col)))
          kept[dup] = d;
      } else if (nkept < 256) {
        kept[nkept++] = d;
      }
    }
    for (int i = 0; i < nkept; i++)
      completion_item(m, kept[i], kept[i]->name, items);
    json_obj_set(p, "scope", json_str("default"));
  }

  free(lt);
  json_obj_set(p, "items", items);
  return p;
}

/* Error built-in members (message/kind) hover info. */
static Json *error_member_payload(Model *m, SOcc *o) {
  (void)m;
  Json *p = json_new(JSON_OBJ);
  json_obj_set(p, "found", json_bool(1));
  json_obj_set(p, "word", json_str(o->name));
  json_obj_set(p, "kind", json_str("error-member"));
  json_obj_set(p, "type", json_str(strcmp(o->name, "message") == 0
                                       ? "Text" : "Text"));
  json_obj_set(p, "signature",
               json_str(strcmp(o->name, "message") == 0
                            ? "Error.message as Text"
                            : "Error.kind as Text"));
  return p;
}

/* hover/definition target lookup: occurrence first, then word-based
 * window resolution (annotations and other no-node positions). */
typedef struct {
  SOcc *occ;
  SDecl *decl;
  int builtin;      /* builtin type name at the cursor */
  char word[128];
} Target;

static Target find_target(Model *m, int line0, int col0) {
  Target t;
  memset(&t, 0, sizeof t);
  int line1 = line0 + 1, col1 = col0 + 1;
  const char *entry_path = m->entry && m->entry->path ? m->entry->path : "";
  t.occ = occ_at(m, entry_path, line1, col1);
  if (t.occ) {
    snprintf(t.word, sizeof t.word, "%s", t.occ->name);
    t.decl = t.occ->target;
    if (!t.decl && is_builtin_type_name(t.word))
      t.builtin = 1;
  } else {
    int wl, wc;
    if (!word_at_cursor(m->cs, entry_path, line1, col1, t.word,
                        (int)sizeof t.word, &wl, &wc))
      return t;
    if (is_builtin_type_name(t.word)) {
      t.builtin = 1;
      return t;
    }
    t.decl = resolve_at_cursor(m, t.word, line1, col1);
  }
  return t;
}

static Json *query_hover(Model *m, int line0, int col0) {
  Target t = find_target(m, line0, col0);
  Json *p = json_new(JSON_OBJ);
  if (!t.word[0]) {
    json_obj_set(p, "found", json_bool(0));
    return p;
  }
  json_obj_set(p, "word", json_str(t.word));

  /* Error.message / Error.kind */
  if (t.occ && !t.decl && t.occ->node && t.occ->node->kind == N_MEMBER &&
      t.occ->node->a && t.occ->node->a->type &&
      t.occ->node->a->type->kind == TY_ERROR &&
      (strcmp(t.word, "message") == 0 || strcmp(t.word, "kind") == 0))
    return error_member_payload(m, t.occ);

  if (t.builtin) {
    json_obj_set(p, "found", json_bool(1));
    json_obj_set(p, "kind", json_str("builtin"));
    json_obj_set(p, "signature", json_str(t.word));
    json_obj_set(p, "documentation",
                 json_str("built-in type (no source declaration)"));
    return p;
  }
  if (!t.decl) {
    json_obj_set(p, "found", json_bool(0));
    if (t.occ) {
      /* named occurrence that does not resolve (sema error) */
      json_obj_set(p, "kind", json_str("unresolved"));
    }
    return p;
  }
  if (t.decl->dkind == DK_PRELUDE) {
    json_obj_set(p, "found", json_bool(1));
    json_obj_set(p, "kind", json_str("prelude"));
    json_obj_set(p, "word", json_str(t.decl->name));
    return p;
  }

  json_obj_set(p, "found", json_bool(1));
  decl_payload(m, t.decl, p);
  /* expression type at the cursor (call results etc.) */
  if (t.occ && t.occ->ty) {
    const char *tt = ty_text(m->cs, t.occ->ty);
    if (tt) json_obj_set(p, "type", json_str(tt));
  }
  if (t.occ) {
    json_obj_set(p, "occurrence_line", json_num(t.occ->line - 1));
    json_obj_set(p, "occurrence_col", json_num(t.occ->col - 1));
  }
  return p;
}

static Json *query_definition(Model *m, int line0, int col0) {
  Target t = find_target(m, line0, col0);
  Json *p = json_new(JSON_OBJ);
  if (!t.word[0]) {
    json_obj_set(p, "found", json_bool(0));
    return p;
  }
  json_obj_set(p, "word", json_str(t.word));
  if (t.builtin) {
    json_obj_set(p, "found", json_bool(1));
    json_obj_set(p, "kind", json_str("builtin"));
    json_obj_set(p, "note",
                 json_str("built-in type (no source declaration)"));
    return p;
  }
  if (!t.decl) {
    json_obj_set(p, "found", json_bool(0));
    return p;
  }
  if (t.decl->dkind == DK_PRELUDE) {
    json_obj_set(p, "found", json_bool(1));
    json_obj_set(p, "kind", json_str("prelude"));
    json_obj_set(p, "note",
                 json_str("built-in prelude symbol (no source definition)"));
    return p;
  }
  json_obj_set(p, "found", json_bool(1));
  decl_payload(m, t.decl, p);
  return p;
}

static int occ_cmp(const void *a, const void *b) {
  const SOcc *x = a, *y = b;
  int c = strcmp(x->file, y->file);
  if (c) return c;
  if (x->line != y->line) return x->line - y->line;
  return x->col - y->col;
}

static Json *query_references(Model *m, int line0, int col0) {
  Target t = find_target(m, line0, col0);
  Json *p = json_new(JSON_OBJ);
  if (!t.word[0]) {
    json_obj_set(p, "found", json_bool(0));
    json_obj_set(p, "count", json_num(0));
    json_obj_set(p, "refs", json_new(JSON_ARR));
    return p;
  }
  json_obj_set(p, "word", json_str(t.word));
  if (!t.decl) {
    json_obj_set(p, "found", json_bool(0));
    json_obj_set(p, "count", json_num(0));
    json_obj_set(p, "refs", json_new(JSON_ARR));
    return p;
  }
  json_obj_set(p, "found", json_bool(1));
  char *id = decl_id(m, t.decl);
  json_obj_set(p, "id", json_str(id));
  free(id);
  json_obj_set(p, "kind", json_str(dkind_str(t.decl->dkind)));

  /* collect matching occurrences and sort them for determinism */
  int n = 0;
  for (int i = 0; i < m->noccs; i++)
    if (m->occs[i].target == t.decl) n++;
  SOcc *arr = xmalloc(sizeof(SOcc) * (size_t)(n ? n : 1));
  int k = 0;
  for (int i = 0; i < m->noccs; i++)
    if (m->occs[i].target == t.decl) arr[k++] = m->occs[i];
  qsort(arr, (size_t)k, sizeof(SOcc), occ_cmp);

  Json *refs = json_new(JSON_ARR);
  for (int i = 0; i < k; i++) {
    Json *o = json_new(JSON_OBJ);
    json_obj_set(o, "uri", json_str(uri_for(m, arr[i].file)));
    json_obj_set(o, "line", json_num(arr[i].line - 1));
    json_obj_set(o, "col", json_num(arr[i].col - 1));
    add_range(o, arr[i].line - 1, arr[i].col - 1,
              arr[i].col - 1 + arr[i].nbytes);
    json_obj_set(o, "is_decl", json_bool(arr[i].is_decl));
    json_obj_set(o, "kind", json_str(dkind_str(t.decl->dkind)));
    json_arr_push(refs, o);
  }
  free(arr);
  json_obj_set(p, "count", json_num(k));
  json_obj_set(p, "refs", refs);
  return p;
}

/* Validate a rename target with the lexer: exactly one identifier
 * token followed by EOF (keywords and garbage are rejected). */
static int valid_ident_token(const char *s) {
  if (!s || !*s) return 0;
  Source *src = source_from_string("<rename>", s);
  Lexer lx;
  lexer_init(&lx, src, NULL);
  Token t = lexer_next(&lx);
  int ok = (t.kind == TK_IDENT);
  if (ok) {
    Token t2 = lexer_next(&lx);
    ok = (t2.kind == TK_EOF);
    token_free(&t2);
  }
  token_free(&t);
  source_free(src);
  return ok;
}

static Json *query_rename(Model *m, int line0, int col0, const char *new_name) {
  Json *p = json_new(JSON_OBJ);
  Target t = find_target(m, line0, col0);
  if (!t.word[0] || !t.decl) {
    json_obj_set(p, "ok", json_bool(0));
    json_obj_set(p, "word", json_str(t.word));
    json_obj_set(p, "reason",
                 json_str("no renameable symbol at this position"));
    return p;
  }
  if (!new_name || !valid_ident_token(new_name)) {
    json_obj_set(p, "ok", json_bool(0));
    json_obj_set(p, "word", json_str(t.word));
    json_obj_set(p, "reason",
                 json_str("new_name must be a single identifier (not a "
                          "keyword)"));
    return p;
  }
  if (t.decl->dkind == DK_PRELUDE) {
    json_obj_set(p, "ok", json_bool(0));
    json_obj_set(p, "word", json_str(t.word));
    json_obj_set(p, "reason",
                 json_str("prelude builtins have no source declaration to "
                          "rename"));
    return p;
  }
  if (t.decl->dkind == DK_MODULE && (!t.decl->node || !t.decl->node->s)) {
    json_obj_set(p, "ok", json_bool(0));
    json_obj_set(p, "word", json_str(t.word));
    json_obj_set(p, "reason",
                 json_str("renaming a bare module name is not supported "
                          "(it is the module's file name; use 'use ... as "
                          "Alias' to choose a name)"));
    return p;
  }
  if (is_builtin_type_name(new_name)) {
    json_obj_set(p, "ok", json_bool(0));
    json_obj_set(p, "word", json_str(t.word));
    json_obj_set(p, "reason",
                 json_str("new_name is a built-in type name"));
    return p;
  }
  /* same-scope conflict (mirrors sema's duplicate check) */
  if (t.decl->frame) {
    for (SDecl *d = t.decl->frame->decls; d; d = d->frame_next)
      if (d != t.decl && strcmp(d->name, new_name) == 0) {
        json_obj_set(p, "ok", json_bool(0));
        json_obj_set(p, "word", json_str(t.word));
        json_obj_set(p, "reason",
                     json_str("name is already declared in this scope"));
        return p;
      }
  }
  /* safety: unresolved occurrences of the same name could be missed
   * edits (broken code after rename) — refuse instead */
  for (int i = 0; i < m->noccs; i++) {
    SOcc *o = &m->occs[i];
    if (!o->target && strcmp(o->name, t.word) == 0 && !o->is_decl) {
      json_obj_set(p, "ok", json_bool(0));
      json_obj_set(p, "word", json_str(t.word));
      json_obj_set(p, "reason",
                   json_str("cannot rename safely: unresolved occurrences "
                            "of this name exist (fix errors first)"));
      return p;
    }
  }

  int n = 0;
  for (int i = 0; i < m->noccs; i++)
    if (m->occs[i].target == t.decl) n++;
  SOcc *arr = xmalloc(sizeof(SOcc) * (size_t)(n ? n : 1));
  int k = 0;
  for (int i = 0; i < m->noccs; i++)
    if (m->occs[i].target == t.decl) arr[k++] = m->occs[i];
  qsort(arr, (size_t)k, sizeof(SOcc), occ_cmp);

  Json *edits = json_new(JSON_ARR);
  for (int i = 0; i < k; i++) {
    Json *o = json_new(JSON_OBJ);
    json_obj_set(o, "uri", json_str(uri_for(m, arr[i].file)));
    json_obj_set(o, "line", json_num(arr[i].line - 1));
    json_obj_set(o, "col", json_num(arr[i].col - 1));
    json_obj_set(o, "length", json_num(arr[i].nbytes));
    add_range(o, arr[i].line - 1, arr[i].col - 1,
              arr[i].col - 1 + arr[i].nbytes);
    json_obj_set(o, "new_text", json_str(new_name));
    json_arr_push(edits, o);
  }
  free(arr);
  json_obj_set(p, "ok", json_bool(1));
  json_obj_set(p, "word", json_str(t.word));
  json_obj_set(p, "new_name", json_str(new_name));
  json_obj_set(p, "count", json_num(k));
  json_obj_set(p, "edits", edits);
  return p;
}

/* ================= entry point ======================================= */

char *semq_query(CompileSession *cs, const char *op,
                 const SemqUriMap *urimap, int nurimap,
                 const char *entry_path,
                 int line, int col,
                 const char *prefix, const char *new_name) {
  Model *m = model_build(cs, entry_path, urimap, nurimap);
  Json *payload;
  if (strcmp(op, "model") == 0)
    payload = query_model(m);
  else if (strcmp(op, "completion") == 0)
    payload = query_completion(m, line, col, prefix);
  else if (strcmp(op, "hover") == 0) {
    payload = query_hover(m, line, col);
  }
  else if (strcmp(op, "definition") == 0)
    payload = query_definition(m, line, col);
  else if (strcmp(op, "references") == 0)
    payload = query_references(m, line, col);
  else if (strcmp(op, "rename") == 0)
    payload = query_rename(m, line, col, new_name);
  else {
    payload = json_new(JSON_OBJ);
    json_obj_set(payload, "error", json_str("unknown query op"));
  }

  Json *root = json_new(JSON_OBJ);
  json_obj_set(root, "op", json_str(op));
  json_obj_set(root, "engine",
               json_str(cs->errs.len ? "parse" : "sema"));
  json_obj_set(root, "payload", payload);
  char *out = json_dump(root, 0);
  json_free(root);
  model_free(m);
  return out ? out : xstrdup("{\"error\":\"json dump failed\"}");
}

void semq_free(char *json) {
  free(json);
}
