/* POORIA unit tests: lexer, parser, sema, verifier, VM pieces. */
#include "common.h"
#include "source.h"
#include "lexer.h"
#include "parser.h"
#include "ast.h"
#include "compile.h"
#include "bc.h"
#include "value.h"
#include "fmt.h"
#include "vm.h"

static int failures = 0, checks = 0;

#define CHECK(cond, ...) do { \
    checks++; \
    if (!(cond)) { \
      failures++; \
      printf("FAIL %s:%d: ", __FILE__, __LINE__); \
      printf(__VA_ARGS__); \
      printf("\n"); \
    } \
  } while (0)

/* ---- lexer tests ------------------------------------------------------ */

static void test_lex_basic(void) {
  Source *s = source_from_string("<t>", "let x be 42. # comment\nset x to 1.5.");
  DiagList errs; diags_init(&errs);
  Lexer lx; lexer_init(&lx, s, &errs);
  TokenKind want[] = {
    TK_LET, TK_IDENT, TK_BE, TK_INT, TK_DOT_END,
    TK_SET, TK_IDENT, TK_TO, TK_FLOAT, TK_DOT_END, TK_EOF
  };
  for (int i = 0; ; i++) {
    Token t = lexer_next(&lx);
    CHECK(t.kind == want[i], "token %d: got %s want %s", i,
          token_kind_name(t.kind), token_kind_name(want[i]));
    if (t.kind == TK_INT) CHECK(t.i == 42, "int value %lld", (long long)t.i);
    if (t.kind == TK_FLOAT) CHECK(t.n == 1.5, "float value %f", t.n);
    int done = (t.kind == TK_EOF || t.kind == TK_ERROR);
    token_free(&t);
    if (done) break;
  }
  CHECK(errs.len == 0, "unexpected lexer errors: %d", errs.len);
  diags_free(&errs);
  source_free(s);
}

static void test_lex_dot_rules(void) {
  /* '.' before identifier = member; otherwise = statement end */
  Source *s = source_from_string("<t>", "a.b a. b 5.5 5.");
  DiagList errs; diags_init(&errs);
  Lexer lx; lexer_init(&lx, s, &errs);
  TokenKind want[] = {
    TK_IDENT, TK_DOT, TK_IDENT, TK_IDENT, TK_DOT_END, TK_IDENT,
    TK_FLOAT, TK_INT, TK_DOT_END, TK_EOF
  };
  for (int i = 0; ; i++) {
    Token t = lexer_next(&lx);
    CHECK(t.kind == want[i], "dot token %d: got %s want %s", i,
          token_kind_name(t.kind), token_kind_name(want[i]));
    if (t.kind == TK_FLOAT) CHECK(t.n == 5.5, "float %f", t.n);
    if (t.kind == TK_INT) CHECK(t.i == 5, "int %lld", (long long)t.i);
    int done = (t.kind == TK_EOF || t.kind == TK_ERROR);
    token_free(&t);
    if (done) break;
  }
  CHECK(errs.len == 0, "lexer errors: %d", errs.len);
  diags_free(&errs);
  source_free(s);
}

static void test_lex_strings(void) {
  Source *s = source_from_string("<t>", "\"hi\\n\\t\\\"there\" 0xFF 1_000 2e10");
  DiagList errs; diags_init(&errs);
  Lexer lx; lexer_init(&lx, s, &errs);
  Token t = lexer_next(&lx);
  CHECK(t.kind == TK_STRING, "want string got %s", token_kind_name(t.kind));
  CHECK(t.s && strcmp(t.s, "hi\n\t\"there") == 0, "string content: %s", t.s ? t.s : "(null)");
  token_free(&t);
  t = lexer_next(&lx);
  CHECK(t.kind == TK_INT && t.i == 255, "hex literal");
  token_free(&t);
  t = lexer_next(&lx);
  CHECK(t.kind == TK_INT && t.i == 1000, "underscore literal");
  token_free(&t);
  t = lexer_next(&lx);
  CHECK(t.kind == TK_FLOAT && t.n == 20000000000.0, "exponent literal got %f", t.kind == TK_FLOAT ? t.n : 0);
  token_free(&t);
  CHECK(errs.len == 0, "lexer errors: %d", errs.len);
  diags_free(&errs);
  source_free(s);
}

static void test_lex_keywords(void) {
  Source *s = source_from_string("<t>", "use type function native as let fix be set to if then else while do for in from by return break continue raise attempt rescue end and or not true false nil");
  DiagList errs; diags_init(&errs);
  Lexer lx; lexer_init(&lx, s, &errs);
  int n = 0;
  for (;;) {
    Token t = lexer_next(&lx);
    n++;
    if (t.kind == TK_EOF || t.kind == TK_ERROR) { token_free(&t); break; }
    CHECK(t.kind >= TK_USE && t.kind <= TK_NIL, "keyword %d got %s", n, token_kind_name(t.kind));
    token_free(&t);
  }
  CHECK(n == 33, "keyword count %d want 33", n); /* 32 keywords + EOF */
  CHECK(errs.len == 0, "lexer errors: %d", errs.len);
  diags_free(&errs);
  source_free(s);
}

/* ---- parser tests ----------------------------------------------------- */

static Node *parse_str(Arena *a, DiagList *errs, const char *src) {
  Source *s = source_from_string("<t>", src);
  Parser p;
  parser_init(&p, s, a, errs);
  Node *n = parse_program(&p);
  source_free(s);
  return n;
}

static void test_parse_program(void) {
  Arena a; arena_init(&a);
  DiagList errs; diags_init(&errs);
  const char *src =
    "use Math.\n"
    "type Point { x as Int, y as Int }\n"
    "function add(a as Int, b as Int) as Int\n"
    "  return a + b.\n"
    "end\n"
    "let p be Point { x: 1, y: 2 }.\n"
    "set p.x to add(p.x, 10).\n"
    "if p.x > 5 then print(\"big\"). else print(\"small\"). end\n";
  Node *prog = parse_str(&a, &errs, src);
  CHECK(prog != NULL, "parse failed: %s", errs.len ? errs.items[0].msg : "?");
  if (prog) {
    CHECK(prog->n_items == 6, "item count %d want 6", prog->n_items);
    CHECK(prog->items[0]->kind == N_USE, "item0 use");
    CHECK(prog->items[1]->kind == N_TYPEDECL, "item1 type");
    CHECK(prog->items[1]->n_items == 2, "type has 2 fields");
    CHECK(prog->items[2]->kind == N_FUNCDECL, "item2 func");
    CHECK(prog->items[2]->n_items == 2, "func has 2 params");
    CHECK(prog->items[2]->ret != NULL, "func return type");
    CHECK(prog->items[3]->kind == N_LET, "item3 let");
    CHECK(prog->items[3]->a->kind == N_RECLIT, "record literal");
    CHECK(prog->items[4]->kind == N_SET, "item4 set");
    CHECK(prog->items[4]->a->kind == N_MEMBER, "set member lvalue");
    CHECK(prog->items[5]->kind == N_IF, "item5 if");
    CHECK(prog->items[5]->c != NULL, "else branch");
  }
  CHECK(errs.len == 0, "parse errors: %s", errs.len ? errs.items[0].msg : "");
  diags_free(&errs);
  arena_free(&a);
}

static void test_parse_expressions(void) {
  Arena a; arena_init(&a);
  DiagList errs; diags_init(&errs);
  Node *prog = parse_str(&a, &errs,
    "let x be 1 + 2 * 3 - -4.\n"
    "let y be not true and false or 1 < 2.\n"
    "let z be xs[0].field(1, \"two\")[3].\n"
    "let l be [1, 2, 3].\n"
    "let m be { \"a\": 1, \"b\": 2 }.\n"
    "let f be function(n as Int) as Int\n return n.\n end.\n");
  CHECK(prog != NULL, "parse failed: %s", errs.len ? errs.items[0].msg : "?");
  if (prog) {
    CHECK(prog->n_items == 6, "items %d", prog->n_items);
    CHECK(prog->items[0]->a->kind == N_BINARY, "arith tree");
    CHECK(prog->items[2]->a->kind == N_INDEX, "postfix chain top is index");
    CHECK(prog->items[4]->a->kind == N_MAPLIT, "map literal");
    CHECK(prog->items[5]->a->kind == N_FUNCEXPR, "function expression");
  }
  CHECK(errs.len == 0, "parse errors: %s", errs.len ? errs.items[0].msg : "");
  diags_free(&errs);
  arena_free(&a);
}

static void test_parse_errors(void) {
  Arena a; arena_init(&a);
  DiagList errs; diags_init(&errs);
  Node *prog = parse_str(&a, &errs, "let x be 1\n"); /* missing '.' */
  CHECK(prog == NULL, "missing dot must fail");
  CHECK(errs.len == 1, "one error got %d", errs.len);
  diags_free(&errs);
  arena_free(&a);

  arena_init(&a);
  diags_init(&errs);
  prog = parse_str(&a, &errs, "set x = 5.\n"); /* '=' is illegal in POORIA */
  CHECK(prog == NULL, "'=' must fail");
  diags_free(&errs);
  arena_free(&a);
}

static void test_parse_control(void) {
  Arena a; arena_init(&a);
  DiagList errs; diags_init(&errs);
  Node *prog = parse_str(&a, &errs,
    "while ready do break. end\n"
    "for i from 1 to 10 by 2 do continue. end\n"
    "for item in items do print(item). end\n"
    "attempt\n risky().\nrescue e as Error\n print(e.message).\nend\n"
    "fix N be 3.\n"
    "native sqrt(x as Num) as Num.\n");
  CHECK(prog != NULL, "parse failed: %s", errs.len ? errs.items[0].msg : "?");
  if (prog) {
    CHECK(prog->n_items == 6, "items %d want 6", prog->n_items);
    CHECK(prog->items[0]->kind == N_WHILE, "while");
    CHECK(prog->items[1]->kind == N_FORRANGE, "for-range");
    CHECK(prog->items[1]->c != NULL, "has step");
    CHECK(prog->items[2]->kind == N_FORIN, "for-in");
    CHECK(prog->items[3]->kind == N_ATTEMPT, "attempt");
    CHECK(prog->items[3]->name && strcmp(prog->items[3]->name, "e") == 0, "rescue name");
    CHECK(prog->items[4]->kind == N_FIX, "fix");
    CHECK(prog->items[5]->kind == N_NATIVEDECL, "native");
  }
  CHECK(errs.len == 0, "parse errors: %s", errs.len ? errs.items[0].msg : "");
  diags_free(&errs);
  arena_free(&a);
}


/* ---- sema tests -------------------------------------------------------- */
#include "sema.h"

typedef struct { const char *src; int want_ok; const char *want_err_sub; } SemaCase;

static int sema_run(const char *src, DiagList *errs, Node **out_prog, Arena *a) {
  Source *s = source_from_string("<t>", src);
  Parser p;
  parser_init(&p, s, a, errs);
  Node *prog = parse_program(&p);
  source_free(s);
  if (!prog) return 0;
  if (out_prog) *out_prog = prog;
  SemaEnv env;
  memset(&env, 0, sizeof env);
  env.a = a;
  env.errs = errs;
  static ModuleInfo mod;
  memset(&mod, 0, sizeof mod);
  mod.name = "main";
  return sema_analyze(&env, prog, &mod, ".", POR_N_PRELUDE);
}

/* ---- por fmt: idempotency, comment preservation, error handling ------- */
static void test_fmt(void) {
  static const char *ok_cases[] = {
    "let x be 1.",
    "let x be 1 + 2 * 3.",
    "let x be (1 + 2) * 3.",
    "if 1 < 2 then\n  print(\"a\").\nelse\n  print(\"b\").\nend",
    "for i from 1 to 10 by 2 do\n  print(to_text(i)).\nend",
    "while false do\n  break.\nend",
    "function f(a as Int) as Int\n  return a.\nend",
    "let m as Map[Text, Int] be {\"a\": 1}.",
    "let p be Point { x: 1, y: 2 }.",
    "attempt\n  raise \"x\".\nrescue e as Error\n  print(e.message).\nend",
    "let f be function() as Void\n  print(\"hi\").\nend.",
    "use Strings.\nprint(Strings.upper(\"a\")).",
    "fix n be 3.",
    "set n to n + 1.",
    "let x be 0.1 + 0.2.",
    "let s be \"line\\nquote\\\"here\".",
    "# just a comment\nlet x be 1.  # trailing",
    "",
  };
  for (size_t i = 0; i < sizeof ok_cases / sizeof *ok_cases; i++) {
    DiagList d;
    diags_init(&d);
    char *f1 = por_fmt(ok_cases[i], strlen(ok_cases[i]), "<t>", &d);
    CHECK(f1 != NULL, "fmt case %zu failed to format (diags=%d)",
          i, d.len);
    if (f1) {
      diags_free(&d);
      diags_init(&d);
      char *f2 = por_fmt(f1, strlen(f1), "<t>", &d);
      CHECK(f2 != NULL && strcmp(f1, f2) == 0,
            "fmt case %zu not idempotent\n  first: %s\n  second: %s",
            i, f1, f2 ? f2 : "(null)");
      free(f1);
      free(f2);
    }
    diags_free(&d);
  }
  /* comments survive formatting */
  {
    const char *src = "# top\nlet x be 1.  # side\n";
    DiagList d;
    diags_init(&d);
    char *f = por_fmt(src, strlen(src), "<t>", &d);
    diags_free(&d);
    CHECK(f && strstr(f, "# top") && strstr(f, "# side"),
          "fmt lost a comment: %s", f ? f : "(null)");
    free(f);
  }
  /* syntax errors: refuse with NULL and report diagnostics */
  {
    const char *src = "let x be .";
    DiagList d;
    diags_init(&d);
    char *f = por_fmt(src, strlen(src), "<bad>", &d);
    CHECK(f == NULL && d.len > 0,
          "fmt should refuse syntax errors (out=%s, diags=%d)",
          f ? "non-null" : "null", d.len);
    free(f);
    diags_free(&d);
  }
}

static void test_sema_ok(void) {
  const char *cases[] = {
    "let x be 1.\nset x to x + 2.\n",
    "let s be \"hi\".\nlet t be s + \" there\".\n",
    "function f(a as Int, b as Int) as Int\n return a * b.\nend\nlet r be f(2, 3).\n",
    "type P { x as Int }\nlet p be P { x: 1 }.\nset p.x to 9.\n",
    "let xs be [1, 2, 3].\nlet a be xs[0].\nset xs[1] to 5.\n",
    "let m be { \"a\": 1 }.\nlet v be m[\"a\"].\n",
    "if 1 < 2 then let a be 1. end\nwhile false do break. end\n",
    "for i from 1 to 3 do let s be i. end\n",
    "for x in [1,2] do let y be x. end\n",
    "attempt\n raise \"boom\".\nrescue e as Error\n let m be e.message.\nend\n",
    "let f be function(n as Int) as Int\n return n + 1.\nend.\nlet g be f(1).\n",
    "function fact(n as Int) as Int\n if n <= 1 then return 1.\n end\n return n * fact(n - 1).\nend\n",
    "let x as Num be 3.\n",             /* Int -> Num widening */
    /* top-level function signatures are hoisted: mutual recursion */
    "function even(n as Int) as Bool\n if n == 0 then return true. end\n"
    " return odd(n - 1).\nend\n"
    "function odd(n as Int) as Bool\n if n == 0 then return false. end\n"
    " return even(n - 1).\nend\n"
    "let r be even(4).\n",
    /* prelude assert (spec 7.1) */
    "assert(true, \"fine\").\n",
    /* T-1: literal element join (spec 5.2) */
    "let l as List[Num] be [1, 2.5].\n",
    "let l as List[Int] be [].\n",
    "let m as Map[Text, Num] be { \"a\": 1, \"b\": 2.5 }.\n",
    /* spec 5.3: arithmetic/comparison through Any (static side) */
    "let a as Any be 1.\nlet b be a + 2.5.\nlet c be a * 3.\n"
    "let d be a < 10.\n",
    "let e be 1 / 0.\n",                /* arithmetic type-wise fine */
    "fix PI be 3.\n",
    "let b be not (1 < 2) and true or false.\n",
    "native sq(x as Num) as Num.\nlet y be sq(2.0).\n",
  };
  for (int i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
    Arena a; arena_init(&a);
    DiagList errs; diags_init(&errs);
    int ok = sema_run(cases[i], &errs, NULL, &a);
    CHECK(ok, "sema case %d should pass: %s", i, errs.len ? errs.items[0].msg : "");
    diags_free(&errs);
    arena_free(&a);
  }
}

static void test_sema_errors(void) {
  SemaCase cases[] = {
    {"let x be 1.\nset y to 2.\n", 0, "undeclared"},
    {"let x be 1.\nx = 2.\n", 0, NULL},              /* parser error on '=' */
    {"let x be 1 + true.\n", 0, "requires two Int"},
    {"let a as Any be 1.\nlet x be a + \"s\".\n", 0, "requires two Int"},
    /* prelude assert: strict parameter types */
    {"assert(1, \"x\").\n", 0, "expected Bool"},
    {"assert(true, 42).\n", 0, "expected Text"},
    /* T-1: mixed Int/Num literal no longer fits List[Int]/Map[..,Int] */
    {"let l as List[Int] be [1, 2.5].\n", 0, "cannot assign"},
    {"let m as Map[Text, Int] be { \"a\": 1, \"b\": 2.5 }.\n", 0, "cannot assign"},
    {"let x be 1.\nset x to \"s\".\n", 0, "cannot assign"},
    {"function f() as Int\nend\n", 0, "without returning"},
    {"function f() as Int\n return \"s\".\nend\n", 0, "cannot assign"},
    {"if 1 then let x be 1. end\n", 0, "must be Bool"},
    {"let x be undefined_name.\n", 0, "undefined"},
    {"type P { x as Int }\nlet p be P { y: 1 }.\n", 0, "no field 'y'"},
    {"type P { x as Int }\nlet p be P { x: \"s\" }.\n", 0, "expected Int"},
    {"fix k be 1.\nset k to 2.\n", 0, "fix"},
    {"break.\n", 0, "outside of a loop"},
    {"return 1.\n", 0, "outside of a function"},
    {"let x be 1.\nlet x be 2.\n", 0, "already declared"},
    {"let a be 1.\nlet b be a(1).\n", 0, "not callable"},
    {"let n be 1 + 1.5.\n", 0, "requires two Int"},
    {"let t be \"a\" < \"b\". let u be \"a\" < 1.\n", 0, "cannot order"},
    {"let xs be [1].\nlet v be xs[\"a\"].\n", 0, "index must be Int"},
    {"let x be 5.\n", 1, NULL},  /* sanity: valid */
    {"let l be [].\nlet x be l[0].\n", 1, NULL},
    {"while 1 do end\n", 0, "must be Bool"},
    {"let x be nil.\n", 0, "cannot infer"},
    {"let x as Any be nil.\n", 1, NULL},
    {"let x as Text be nil.\n", 0, "cannot assign Nil to Text"},
    {"let x as Int be nil.\n", 0, "cannot assign Nil to Int"},
    {"let x as List[Any] be nil.\n", 0, "cannot assign Nil to List[Any]"},
    {"attempt\n let x be 1.\nrescue\n let y be 2.\nend\n", 1, NULL},
    {"let x be 1.\nset x to 2.\nset x to 3.\n", 1, NULL},
  };
  for (int i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
    Arena a; arena_init(&a);
    DiagList errs; diags_init(&errs);
    int ok = sema_run(cases[i].src, &errs, NULL, &a);
    CHECK(ok == cases[i].want_ok, "sema error-case %d: ok=%d want=%d (%s)",
          i, ok, cases[i].want_ok, errs.len ? errs.items[0].msg : "no error");
    if (!ok && cases[i].want_err_sub) {
      int found = 0;
      for (int j = 0; j < errs.len; j++)
        if (strstr(errs.items[j].msg, cases[i].want_err_sub)) found = 1;
      CHECK(found, "sema error-case %d: want substring '%s' in: %s",
            i, cases[i].want_err_sub, errs.len ? errs.items[0].msg : "(none)");
    }
    diags_free(&errs);
    arena_free(&a);
  }
}

static void test_sema_closures(void) {
  const char *src =
    "function outer() as Int\n"
    "  let counter be 0.\n"
    "  function bump() as Void\n"
    "    set counter to counter + 1.\n"
    "  end\n"
    "  bump().\n"
    "  bump().\n"
    "  return counter.\n"
    "end\n"
    "let n be outer().\n";
  Arena a; arena_init(&a);
  DiagList errs; diags_init(&errs);
  int ok = sema_run(src, &errs, NULL, &a);
  CHECK(ok, "closure sema failed: %s", errs.len ? errs.items[0].msg : "");
  diags_free(&errs);
  arena_free(&a);
}

/* ---- parser error recovery -------------------------------------------- */

static void test_parse_multi_error(void) {
  /* Two independent statement errors: recovery must report BOTH, while
   * the program itself still fails (NULL) exactly as before. */
  Arena a; arena_init(&a);
  DiagList errs; diags_init(&errs);
  Node *prog = parse_str(&a, &errs,
                         "let x be .\n"
                         "let y be .\n"
                         "use 123.\n"
                         "print(1).\n");
  CHECK(prog == NULL, "program with syntax errors must not parse");
  CHECK(errs.len == 3, "expected 3 syntax errors, got %d", errs.len);
  diags_free(&errs);
  arena_free(&a);

  /* Error cap: a file full of broken statements stops at 10 reports. */
  static const char *broken =
    "let a be .\nlet b be .\nlet c be .\nlet d be .\nlet e be .\n"
    "let f be .\nlet g be .\nlet h be .\nlet i be .\nlet j be .\n"
    "let k be .\nlet l be .\nprint(1).\n";
  arena_init(&a);
  diags_init(&errs);
  prog = parse_str(&a, &errs, broken);
  CHECK(prog == NULL, "capped program must not parse");
  CHECK(errs.len == 10, "error cap must stop at 10, got %d", errs.len);
  diags_free(&errs);
  arena_free(&a);
}

/* ---- malformed .pbc: format/verifier negative battery ------------------ */

/* Load mutated bytes; must fail cleanly (NULL + message), never crash. */
static void expect_pbc_reject(const uint8_t *data, size_t len,
                              const char *label, const char *needle) {
  char *err = NULL;
  Image *im = pbc_load(data, len, &err);
  CHECK(im == NULL, "%s: malformed bytecode was accepted", label);
  if (im) { image_free(im); free(im); }
  CHECK(err != NULL, "%s: rejected without a message", label);
  if (err && needle)
    CHECK(strstr(err, needle) != NULL, "%s: message '%s' lacks '%s'",
          label, err, needle);
  free(err);
}

static void test_pbc_negative(void) {
  CompileSession cs;
  cs_init(&cs);
  char *err = NULL;
  Image *src = cs_compile_string(&cs, "<pbc-test>",
                                 "let x be 41.\nprint(x + 1).\n", &err);
  CHECK(src != NULL, "compile base program: %s", err ? err : "?");
  if (!src) { cs_free(&cs); return; }

  size_t len = 0;
  uint8_t *base = pbc_serialize(src, &len);
  CHECK(base != NULL && len > 16, "serialize base program");
  if (!base) { cs_free(&cs); return; }

  /* too small for a header */
  expect_pbc_reject(base, 0, "empty", "too small");
  expect_pbc_reject(base, 8, "short header", "too small");
  expect_pbc_reject(base, 15, "15 bytes", "too small");

  /* bad magic */
  uint8_t *m = malloc(len);
  memcpy(m, base, len);
  m[0] = 'X';
  expect_pbc_reject(m, len, "bad magic", "bad magic");

  /* unsupported version */
  memcpy(m, base, len);
  m[4] = (uint8_t)(POR_PBC_VERSION + 1);
  expect_pbc_reject(m, len, "bad version", "unsupported bytecode version");

  /* payload length field disagrees with actual size */
  memcpy(m, base, len);
  m[8]++;
  expect_pbc_reject(m, len, "length field", "length field mismatch");

  /* checksum corruption */
  memcpy(m, base, len);
  m[12] ^= 0xFF;
  expect_pbc_reject(m, len, "crc flip", "checksum mismatch");

  /* truncation with a self-consistent header (CRC recomputed): the
   * structural readers must reject it, not read past the buffer. */
  if (len > 20) {
    size_t k = len - 16 - 3; /* drop 3 payload bytes */
    uint8_t *t = malloc(16 + k);
    memcpy(t, base, 16);
    t[8] = (uint8_t)(k & 0xFF);
    t[9] = (uint8_t)((k >> 8) & 0xFF);
    t[10] = (uint8_t)((k >> 16) & 0xFF);
    t[11] = (uint8_t)((k >> 24) & 0xFF);
    uint32_t crc = por_crc32(base + 16, k);
    t[12] = (uint8_t)(crc & 0xFF);
    t[13] = (uint8_t)((crc >> 8) & 0xFF);
    t[14] = (uint8_t)((crc >> 16) & 0xFF);
    t[15] = (uint8_t)((crc >> 24) & 0xFF);
    memcpy(t + 16, base + 16, k);
    expect_pbc_reject(t, 16 + k, "truncated payload", NULL);
    free(t);
  }

  /* first payload dword = absurd constant count, CRC fixed: loader cap */
  memcpy(m, base, len);
  m[16] = m[17] = m[18] = m[19] = 0xFF;
  {
    uint32_t crc = por_crc32(m + 16, len - 16); /* over the MUTATED payload */

    m[12] = (uint8_t)(crc & 0xFF);
    m[13] = (uint8_t)((crc >> 8) & 0xFF);
    m[14] = (uint8_t)((crc >> 16) & 0xFF);
    m[15] = (uint8_t)((crc >> 24) & 0xFF);
  }
  expect_pbc_reject(m, len, "const count bomb", "unreasonable constant count");

  /* byte-flip battery with CRC repaired: each flip must either be
   * rejected cleanly or load a verifier-approved image — never crash,
   * never read out of bounds (ASan exercises this under make test-asan). */
  memcpy(m, base, len);
  size_t offsets[] = {16, 17, 20, len / 2, len > 17 ? len - 1 : 16};
  for (size_t i = 0; i < sizeof offsets / sizeof offsets[0]; i++) {
    size_t off = offsets[i];
    if (off < 16 || off >= len) continue;
    m[off] ^= 0xA5;
    uint32_t crc = por_crc32(m + 16, len - 16);
    m[12] = (uint8_t)(crc & 0xFF);
    m[13] = (uint8_t)((crc >> 8) & 0xFF);
    m[14] = (uint8_t)((crc >> 16) & 0xFF);
    m[15] = (uint8_t)((crc >> 24) & 0xFF);
    char *ferr = NULL;
    Image *got = pbc_load(m, len, &ferr); /* must not crash */
    if (got) { image_free(got); free(got); }
    free(ferr);
    m[off] ^= 0xA5; /* restore for the next offset */
  }
  free(m);
  free(base);
  cs_free(&cs);
}

/* ---- spec 5.3 compatibility matrix ------------------------------------ */

static void test_type_compat(void) {
  Arena a; arena_init(&a);
  Type *T_int = type_int(&a), *T_num = type_num(&a), *T_bool = type_bool(&a);
  Type *T_text = type_text(&a), *T_any = type_any(&a), *T_nil = type_nil(&a);
  Type *T_void = type_void(&a);
  Type *l_int = type_list(&a, T_int);
  Type *l_num = type_list(&a, T_num);
  Type *l_text = type_list(&a, T_text);
  Type *l_any = type_list(&a, T_any);
  Type *m_in = type_map(&a, T_int, T_text);

  /* equality, Any both ways, Int -> Num widening */
  CHECK(type_compatible(T_int, T_int), "Int accepts Int");
  CHECK(type_compatible(T_num, T_int), "Num accepts Int");
  CHECK(!type_compatible(T_int, T_num), "Int must not accept Num");
  CHECK(type_compatible(T_any, T_text), "Any accepts Text");
  CHECK(type_compatible(T_text, T_any), "Text accepts Any");
  CHECK(type_compatible(T_any, T_nil), "Any accepts Nil");
  /* nil flows ONLY into Any (5.3 rule 2) */
  CHECK(!type_compatible(T_text, T_nil), "Text must not accept Nil");
  CHECK(!type_compatible(T_int, T_nil), "Int must not accept Nil");
  CHECK(!type_compatible(l_any, T_nil), "List must not accept Nil");
  CHECK(!type_compatible(T_void, T_nil), "Void must not accept Nil");
  /* no other implicit conversions */
  CHECK(!type_compatible(T_int, T_bool), "Int must not accept Bool");
  CHECK(!type_compatible(T_bool, T_int), "Bool must not accept Int");
  CHECK(!type_compatible(T_text, T_int), "Text must not accept Int");
  CHECK(!type_compatible(T_void, T_int), "Void must not accept Int");
  /* list covariance */
  CHECK(type_compatible(l_num, T_int ? type_list(&a, T_int) : NULL),
        "List[Num] accepts List[Int]");
  CHECK(type_compatible(l_any, l_int), "List[Any] accepts List[Int]");
  CHECK(type_compatible(l_int, l_any), "List[Int] accepts List[Any]");
  CHECK(!type_compatible(l_int, l_text), "List[Int] must not accept List[Text]");
  /* map covariance */
  CHECK(type_compatible(type_map(&a, T_num, T_text), m_in),
        "Map[Num,Text] accepts Map[Int,Text]");
  CHECK(!type_compatible(type_map(&a, T_text, T_text), m_in),
        "Map[Text,Text] must not accept Map[Int,Text]");
  /* Func and Error */
  CHECK(type_compatible(type_func(&a), type_func(&a)), "Func accepts Func");
  CHECK(type_compatible(T_any, type_func(&a)), "Any accepts Func");
  CHECK(!type_compatible(T_int, type_func(&a)), "Int must not accept Func");
  arena_free(&a);
}

/* REPL sessions keep one CompileSession alive: each finished snippet must
 * release its sources and round arena (bounded growth) while declarations,
 * globals and function signatures stay resolvable — including diagnostics
 * that print copied signature names after the round arena is gone. */
static void test_repl_session_bounded(void) {
  CompileSession cs;
  cs_init(&cs);
  char *err = NULL;
  for (int i = 0; i < 64; i++) {
    char src[128];
    snprintf(src, sizeof src,
             "function rf%d(x as Int) as Int\n return x + %d.\nend\n"
             "let rv%d be rf%d(%d).\n",
             i, i, i, i, i);
    Image *im = cs_compile_snippet(&cs, src, &err);
    CHECK(im != NULL, "snippet %d compiles: %s", i, err ? err : "?");
    free(err);
    err = NULL;
    if (!im) break;
    cs_end_round(&cs);
    CHECK(cs.sources.len == 0, "snippet %d: sources released (%d left)",
          i, cs.sources.len);
    CHECK(cs.a_round.head == NULL, "snippet %d: round arena reset", i);
  }
  /* persistent state survives reclamation */
  Image *im = cs_compile_snippet(&cs, "rv63 + rf63(1).\n", &err);
  CHECK(im != NULL, "later snippet sees earlier declarations: %s",
        err ? err : "?");
  free(err);
  err = NULL;
  cs_end_round(&cs);
  /* a diagnostic issued after reclamation reads the copied sig name —
   * under ASan this fails if sig->name still pointed into the AST */
  im = cs_compile_snippet(&cs, "rf63(1, 2).\n", &err);
  CHECK(im == NULL, "arity error still detected after reclamation");
  CHECK(err != NULL && strstr(err, "rf63") != NULL,
        "error names the function: %s", err ? err : "?");
  free(err);
  err = NULL;
  cs_end_round(&cs);
  cs_free(&cs);
}

/* ---- runtime hardening regressions (Phase 3 audit) ------------------- */

/* Malformed-image builders: hand-built Images that must be rejected by
 * pbc_load's verifier, never crash the loader or the VM. */
static Image *build_image(void (*fill)(Image *)) {
  Image *im = malloc(sizeof(Image));
  image_init(im);
  fill(im);
  return im;
}

static void fill_closure_nc_mismatch(Image *im) {
  im->n_protos = 2;
  im->protos = calloc(2, sizeof(Proto));
  Proto *p0 = &im->protos[0];
  p0->name = "init";
  p0->arity = 0;
  p0->n_upvals = 0;
  p0->max_locals = 4;
  /* make_closure(proto1, nc=0) but proto1 declares 1 upvalue:
   * without the verifier check the VM would index cells[0] of a
   * zero-length array */
  static uint8_t code0[] = {OP_MAKE_CLOSURE, 1, 0, 0, OP_POP, OP_PUSH_NIL,
                            OP_RET};
  p0->code = malloc(sizeof code0);
  memcpy(p0->code, code0, sizeof code0);
  p0->code_len = (int)sizeof code0;
  Proto *p1 = &im->protos[1];
  p1->name = "child";
  p1->arity = 0;
  p1->n_upvals = 1;
  p1->max_locals = 2;
  static uint8_t code1[] = {OP_PUSH_NIL, OP_RET};
  p1->code = malloc(sizeof code1);
  memcpy(p1->code, code1, sizeof code1);
  p1->code_len = (int)sizeof code1;
  im->n_modules = 1;
  im->modules = calloc(1, sizeof(ModuleDef));
  im->modules[0].name = "m";
  im->modules[0].init_proto = 0;
  im->modules[0].n_globals = 0;
  im->entry_module = 0;
  im->entry_proto = 0;
}

static void fill_init_upvalues(Image *im) {
  im->n_protos = 1;
  im->protos = calloc(1, sizeof(Proto));
  Proto *p0 = &im->protos[0];
  p0->name = "init";
  p0->arity = 0;
  p0->n_upvals = 1; /* run_init builds the closure with zero cells */
  p0->max_locals = 4;
  static uint8_t code0[] = {OP_PUSH_NIL, OP_RET};
  p0->code = malloc(sizeof code0);
  memcpy(p0->code, code0, sizeof code0);
  p0->code_len = (int)sizeof code0;
  im->n_modules = 1;
  im->modules = calloc(1, sizeof(ModuleDef));
  im->modules[0].name = "m";
  im->modules[0].init_proto = 0;
  im->modules[0].n_globals = 0;
  im->entry_module = 0;
  im->entry_proto = 0;
}

static void fill_frame_stack_bomb(Image *im) {
  im->n_protos = 1;
  im->protos = calloc(1, sizeof(Proto));
  Proto *p0 = &im->protos[0];
  p0->name = "init";
  p0->arity = 0;
  p0->n_upvals = 0;
  p0->max_locals = 65535; /* every frame reserves 65536 slots */
  /* make_closure(self); call 0; pop; jmp back — recursion grows the
   * frame reservation by 64K slots per level; setup_frame must raise a
   * graceful stack fault at VM_STACK_MAX instead of exhausting memory */
  static uint8_t code0[] = {
      OP_MAKE_CLOSURE, 0, 0, 0, OP_CALL, 0, OP_POP, OP_JMP,
      (uint8_t)(-12 & 0xFF), 0xFF, 0xFF, 0xFF};
  p0->code = malloc(sizeof code0);
  memcpy(p0->code, code0, sizeof code0);
  p0->code_len = (int)sizeof code0;
  im->n_modules = 1;
  im->modules = calloc(1, sizeof(ModuleDef));
  im->modules[0].name = "m";
  im->modules[0].init_proto = 0;
  im->modules[0].n_globals = 0;
  im->entry_module = 0;
  im->entry_proto = 0;
}

static void expect_image_reject(void (*fill)(Image *), const char *label,
                                const char *needle) {
  Image *im = build_image(fill);
  size_t len = 0;
  uint8_t *data = pbc_serialize(im, &len);
  CHECK(data != NULL, "%s: serialize failed", label);
  image_free(im);
  free(im);
  if (!data) return;
  expect_pbc_reject(data, len, label, needle);
  free(data);
}

static void test_runtime_hardening(void) {
  /* (a) closure capture count must match the child proto's upvalues */
  expect_image_reject(fill_closure_nc_mismatch, "closure-nc-mismatch",
                      "captures");

  /* (b) module init protos must not capture upvalues */
  expect_image_reject(fill_init_upvalues, "init-upvalues",
                      "captures upvalues");

  /* (c) nested huge frames: graceful fault, not OOM or segfault */
  {
    Image *im = build_image(fill_frame_stack_bomb);
    char *err = NULL;
    VM *vm = vm_create(im, &err);
    CHECK(vm != NULL, "frame-bomb vm_create: %s", err ? err : "?");
    if (vm) {
      char *rerr = NULL;
      int rc = vm_run_program(vm, &rerr);
      CHECK(rc != 0, "frame-bomb: recursion must fault, not succeed");
      CHECK(rerr && strstr(rerr, "stack") != NULL,
            "frame-bomb: expected a graceful stack fault, got '%s'",
            rerr ? rerr : "(null)");
      free(rerr);
      vm_destroy(vm);
    } else {
      free(err);
    }
    image_free(im);
    free(im);
  }

  /* (d) the collector actually frees unrooted objects and keeps roots */
  {
    CompileSession cs;
    cs_init(&cs);
    char *err = NULL;
    Image *im = cs_compile_string(&cs, "<gc-test>", "print(1).\n", &err);
    CHECK(im != NULL, "gc base compile: %s", err ? err : "?");
    if (im) {
      VM *vm = vm_create(im, &err);
      CHECK(vm != NULL, "gc vm_create: %s", err ? err : "?");
      if (vm) {
        size_t base = vm->bytes_alloc;
        for (int i = 0; i < 5000; i++) str_new(vm, "garbage", 7);
        CHECK(vm->bytes_alloc > base + 100000,
              "gc: garbage should be accounted (%zu vs %zu)",
              vm->bytes_alloc, base);
        gc_collect(vm);
        CHECK(vm->bytes_alloc <= base + 64,
              "gc: unrooted garbage not freed (bytes=%zu base=%zu)",
              vm->bytes_alloc, base);

        Str *rooted = str_new(vm, "keepme", 6);
        vm_push(vm, val_obj((Obj *)rooted));
        for (int i = 0; i < 1000; i++) str_new(vm, "more", 4);
        gc_collect(vm);
        Value back = vm_pop(vm);
        CHECK(is_obj(back, OBJ_STR) && ((Str *)back.o)->len == 6 &&
                  memcmp(((Str *)back.o)->bytes, "keepme", 6) == 0,
              "gc: rooted object was collected or corrupted");
        vm_destroy(vm);
      }
      /* im is session-owned (cs_free releases it) */
    }
    cs_free(&cs);
  }

  /* (e) map probes terminate on a table with no empty slots */
  {
    CompileSession cs;
    cs_init(&cs);
    char *err = NULL;
    Image *im = cs_compile_string(&cs, "<map-test>", "print(1).\n", &err);
    if (im) {
      VM *vm = vm_create(im, &err);
      if (vm) {
        Map *m = map_new(vm, 0); /* cap 8 */
        vm_push(vm, val_obj((Obj *)m));
        for (int i = 0; i < m->cap; i++) m->state[i] = 2; /* all tombstones */
        m->len = 0;
        Value out;
        CHECK(map_get(m, val_int(99), &out) == 0,
              "map: get on tombstone-only table must terminate");
        map_set(vm, m, val_int(1), val_int(10));
        CHECK(!vm->has_error && m->len == 1,
              "map: set on tombstone-only table must terminate");
        CHECK(map_delete(m, val_int(2)) == 0,
              "map: delete of absent key must terminate");
        CHECK(map_delete(m, val_int(1)) == 1 && m->len == 0,
              "map: delete of present key");
        map_set(vm, m, val_int(3), val_int(30));
        CHECK(m->len == 1, "map: reinsert after delete-all");
        vm_pop(vm);
        vm_destroy(vm);
      }
      /* im is session-owned (cs_free releases it) */
    } else {
      CHECK(0, "map base compile: %s", err ? err : "?");
    }
    cs_free(&cs);
  }
}

int main(void) {
  test_lex_basic();
  test_lex_dot_rules();
  test_lex_strings();
  test_lex_keywords();
  test_parse_program();
  test_parse_expressions();
  test_parse_errors();
  test_parse_multi_error();
  test_parse_control();
  test_pbc_negative();
  test_runtime_hardening();
  test_repl_session_bounded();
  test_sema_ok();  test_fmt();
  test_sema_errors();
  test_sema_closures();
  test_type_compat();
  printf("unit: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
