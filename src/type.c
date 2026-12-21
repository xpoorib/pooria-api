#include "ast.h"

/* Primitive singletons are stored in static slots (zeroed per arena is not
 * needed for immutability; but arenas are freed wholesale, so we keep the
 * primitives in static storage and never free them). */
static Type T_POISON = {.kind = TY_POISON};
static Type T_INT = {.kind = TY_INT}, T_NUM = {.kind = TY_NUM}, T_BOOL = {.kind = TY_BOOL},
            T_TEXT = {.kind = TY_TEXT}, T_VOID = {.kind = TY_VOID}, T_NIL = {.kind = TY_NIL},
            T_ANY = {.kind = TY_ANY}, T_FUNC = {.kind = TY_FUNC}, T_ERROR = {.kind = TY_ERROR};

Type *type_int(Arena *a)    { (void)a; return &T_INT; }
Type *type_num(Arena *a)    { (void)a; return &T_NUM; }
Type *type_bool(Arena *a)   { (void)a; return &T_BOOL; }
Type *type_text(Arena *a)   { (void)a; return &T_TEXT; }
Type *type_void(Arena *a)   { (void)a; return &T_VOID; }
Type *type_nil(Arena *a)    { (void)a; return &T_NIL; }
Type *type_any(Arena *a)    { (void)a; return &T_ANY; }
Type *type_func(Arena *a)   { (void)a; return &T_FUNC; }
Type *type_error(Arena *a)  { (void)a; return &T_ERROR; }
Type *type_poison(Arena *a) { (void)a; return &T_POISON; }

Type *type_list(Arena *a, Type *elem) {
  Type *t = arena_alloc(a, sizeof(Type));
  t->kind = TY_LIST;
  t->arg0 = elem;
  return t;
}
Type *type_map(Arena *a, Type *k, Type *v) {
  Type *t = arena_alloc(a, sizeof(Type));
  t->kind = TY_MAP;
  t->arg0 = k;
  t->arg1 = v;
  return t;
}
Type *type_record(Arena *a, RecordDef *rec) {
  Type *t = arena_alloc(a, sizeof(Type));
  t->kind = TY_RECORD;
  t->rec = rec;
  t->name = rec->name;
  return t;
}
Type *type_module(Arena *a, ModuleInfo *mi) {
  Type *t = arena_alloc(a, sizeof(Type));
  t->kind = TY_MODULE;
  t->mi = mi;
  t->name = mi->name;
  return t;
}
Type *type_named(Arena *a, const char *name) {
  Type *t = arena_alloc(a, sizeof(Type));
  t->kind = TY_NAMED;
  t->name = arena_strdup(a, name);
  return t;
}

int type_eq(Type *x, Type *y) {
  if (x == y) return 1;
  if (!x || !y) return 0;
  if (x->kind == TY_POISON || y->kind == TY_POISON) return 1;
  if (x->kind != y->kind) return 0;
  switch (x->kind) {
    case TY_LIST: return type_eq(x->arg0, y->arg0);
    case TY_MAP:  return type_eq(x->arg0, y->arg0) && type_eq(x->arg1, y->arg1);
    case TY_RECORD: return x->rec == y->rec;
    case TY_MODULE: return x->mi == y->mi;
    case TY_NAMED: return strcmp(x->name, y->name) == 0;
    default: return 1; /* primitives */
  }
}

int type_compatible(Type *want, Type *got) {
  if (!want || !got) return 1;               /* be permissive on missing info */
  if (want->kind == TY_POISON || got->kind == TY_POISON) return 1;
  if (want == got || type_eq(want, got)) return 1;
  if (want->kind == TY_ANY) return 1;
  if (got->kind == TY_ANY) return 1;
  /* nil flows ONLY into Any (spec 5.3 rule 2); everywhere else a Nil
   * value in a typed slot is a compile error, not a runtime surprise. */
  if (got->kind == TY_NIL) return want->kind == TY_ANY;
  if (want->kind == TY_NUM && got->kind == TY_INT) return 1; /* widening */
  if (want->kind == TY_LIST && got->kind == TY_LIST)
    return type_compatible(want->arg0, got->arg0);
  if (want->kind == TY_MAP && got->kind == TY_MAP)
    return type_compatible(want->arg0, got->arg0) &&
           type_compatible(want->arg1, got->arg1);
  if (want->kind == TY_FUNC && got->kind == TY_FUNC) return 1;
  if (want->kind == TY_ERROR && got->kind == TY_ERROR) return 1;
  return 0;
}

char *type_to_string(Arena *a, Type *t) {
  if (!t) return arena_strdup(a, "?");
  switch (t->kind) {
    case TY_INT: return "Int";
    case TY_NUM: return "Num";
    case TY_BOOL: return "Bool";
    case TY_TEXT: return "Text";
    case TY_VOID: return "Void";
    case TY_NIL: return "Nil";
    case TY_ANY: return "Any";
    case TY_FUNC: return "Func";
    case TY_ERROR: return "Error";
    case TY_LIST: {
      Buf b; buf_init(&b);
      buf_printf(&b, "List[%s]", type_to_string(a, t->arg0));
      char *s = arena_strdup(a, b.data ? b.data : "?");
      buf_free(&b);
      return s;
    }
    case TY_MAP: {
      Buf b; buf_init(&b);
      buf_printf(&b, "Map[%s, %s]", type_to_string(a, t->arg0), type_to_string(a, t->arg1));
      char *s = arena_strdup(a, b.data ? b.data : "?");
      buf_free(&b);
      return s;
    }
    case TY_RECORD: return t->name ? t->name : "record";
    case TY_MODULE: return t->name ? t->name : "module";
    case TY_NAMED: return t->name;
    case TY_POISON: return "<error>";
  }
  return "?";
}

Node *node_new(Arena *a, NodeKind kind, int line, int col, const char *file) {
  Node *n = arena_alloc(a, sizeof(Node));
  n->kind = kind;
  n->line = line;
  n->col = col;
  n->name_line = 0;
  n->name_col = 0;
  n->file = file;
  return n;
}

const char *node_kind_name(NodeKind k) {
  switch (k) {
    case N_PROGRAM: return "program";
    case N_USE: return "use";
    case N_TYPEDECL: return "type declaration";
    case N_FUNCDECL: return "function";
    case N_NATIVEDECL: return "native";
    case N_PARAM: return "parameter";
    case N_LET: return "let";
    case N_FIX: return "fix";
    case N_SET: return "set";
    case N_EXPRSTMT: return "expression statement";
    case N_IF: return "if";
    case N_WHILE: return "while";
    case N_FORIN: return "for-in";
    case N_FORRANGE: return "for-range";
    case N_RETURN: return "return";
    case N_BREAK: return "break";
    case N_CONTINUE: return "continue";
    case N_RAISE: return "raise";
    case N_ATTEMPT: return "attempt";
    case N_BLOCK: return "block";
    case N_BINARY: return "binary";
    case N_UNARY: return "unary";
    case N_CALL: return "call";
    case N_INDEX: return "index";
    case N_MEMBER: return "member";
    case N_IDENT: return "identifier";
    case N_INT: return "int literal";
    case N_FLOAT: return "float literal";
    case N_STR: return "string literal";
    case N_BOOL: return "bool literal";
    case N_NIL: return "nil literal";
    case N_LISTLIT: return "list literal";
    case N_MAPLIT: return "map literal";
    case N_RECLIT: return "record literal";
    case N_FUNCEXPR: return "function expression";
    case N_WIDEN: return "widened expression";
  }
  return "?";
}
