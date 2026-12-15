#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
/* POORIA native functions: the primitives the standard library is built on.
 *
 * These are the only places where the runtime talks to the host OS. Every
 * native receives its arguments on the VM stack (rooted for the GC) and
 * reports failures with vm_raise_msg, which the interpreter turns into a
 * catchable POORIA Error.
 */

#include "vm.h"
#include <math.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "portable.h"

/* ---- small helpers ---------------------------------------------------- */

static int arg_is(Value *args, int argc, int i, ObjKind k) {
  return argc > i && is_obj(args[i], k);
}
static void bad_arg(VM *vm, const char *fn, int i, const char *want) {
  vm_raise_msg(vm, "fault", "%s: argument %d must be %s", fn, i + 1, want);
}

/* ---- prelude ---------------------------------------------------------- */

static Value n_print(VM *vm, Value *args, int argc) {
  (void)argc;
  Buf b;
  buf_init(&b);
  value_to_text(vm, args[0], &b);
  fwrite(b.data ? b.data : "", 1, b.len, vm->out);
  fputc('\n', vm->out);
  fflush(vm->out);
  buf_free(&b);
  return val_nil();
}

static Value n_input(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "input", 0, "Text"); return val_nil(); }
  Str *prompt = (Str *)args[0].o;
  fwrite(prompt->bytes, 1, (size_t)prompt->len, vm->out);
  fflush(vm->out);

  Buf b;
  buf_init(&b);
  int c;
  int got = 0;
  while ((c = fgetc(vm->in)) != EOF) {
    got = 1;
    if (c == '\n') break;
    buf_putc(&b, (char)c);
  }
  if (!got && b.len == 0) {
    buf_free(&b);
    vm_raise_msg(vm, "io", "end of input");
    return val_nil();
  }
  /* strip a trailing CR (CRLF input) */
  if (b.len > 0 && b.data[b.len - 1] == '\r') b.len--, b.data[b.len] = 0;
  Str *s = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(s);
}

static Value n_len(VM *vm, Value *args, int argc) {
  (void)argc;
  Value v = args[0];
  if (is_obj(v, OBJ_STR)) return val_int(str_char_count((Str *)v.o));
  if (is_obj(v, OBJ_LIST)) return val_int(((List *)v.o)->len);
  if (is_obj(v, OBJ_MAP)) return val_int(((Map *)v.o)->len);
  bad_arg(vm, "len", 0, "Text, List or Map");
  return val_nil();
}

static Value n_type_of(VM *vm, Value *args, int argc) {
  (void)argc;
  const char *name;
  Value v = args[0];
  switch (v.tag) {
    case VAL_NIL: name = "Nil"; break;
    case VAL_BOOL: name = "Bool"; break;
    case VAL_INT: name = "Int"; break;
    case VAL_NUM: name = "Num"; break;
    default:
      switch (v.o->kind) {
        case OBJ_STR: name = "Text"; break;
        case OBJ_LIST: name = "List"; break;
        case OBJ_MAP: name = "Map"; break;
        case OBJ_REC: name = vm->im->records[((Rec *)v.o)->rec_idx].name; break;
        case OBJ_CLOSURE: case OBJ_NATIVE: name = "Func"; break;
        case OBJ_MODULE: name = "Module"; break;
        case OBJ_ERROR: name = "Error"; break;
        case OBJ_ITER: name = "Iterator"; break;
        default: name = "Object"; break;
      }
  }
  return val_obj(str_new(vm, name, (int)strlen(name)));
}

static Value n_to_text(VM *vm, Value *args, int argc) {
  (void)argc;
  Buf b;
  buf_init(&b);
  value_to_text(vm, args[0], &b);
  Str *s = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(s);
}

static Value n_to_int(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "to_int", 0, "Text"); return val_nil(); }
  Str *s = (Str *)args[0].o;
  char *end = NULL;
  long long v = strtoll(s->bytes, &end, 10);
  if (end == s->bytes || *end != 0) {
    vm_raise_msg(vm, "fault", "to_int: cannot parse \"%s\" as Int", s->bytes);
    return val_nil();
  }
  return val_int((int64_t)v);
}

static Value n_to_num(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "to_num", 0, "Text"); return val_nil(); }
  Str *s = (Str *)args[0].o;
  char *end = NULL;
  double v = strtod(s->bytes, &end);
  if (end == s->bytes || *end != 0) {
    vm_raise_msg(vm, "fault", "to_num: cannot parse \"%s\" as Num", s->bytes);
    return val_nil();
  }
  return val_num(v);
}

/* ---- math ------------------------------------------------------------- */

#define MATH1(cname, fn)                                                  \
  static Value cname(VM *vm, Value *args, int argc) {                     \
    (void)vm; (void)argc;                                                 \
    if (args[0].tag != VAL_NUM) { bad_arg(vm, #fn, 0, "Num"); return val_nil(); } \
    return val_num(fn(args[0].n));                                        \
  }

MATH1(n_sqrt, sqrt)
MATH1(n_sin, sin)
MATH1(n_cos, cos)
MATH1(n_tan, tan)
MATH1(n_exp, exp)

static Value n_log(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM) { bad_arg(vm, "log", 0, "Num"); return val_nil(); }
  if (args[0].n <= 0) { vm_raise_msg(vm, "fault", "log: domain error"); return val_nil(); }
  return val_num(log(args[0].n));
}

static Value n_pow(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM || args[1].tag != VAL_NUM) {
    vm_raise_msg(vm, "fault", "pow: arguments must be Num");
    return val_nil();
  }
  return val_num(pow(args[0].n, args[1].n));
}

static Value n_atan2(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM || args[1].tag != VAL_NUM) {
    vm_raise_msg(vm, "fault", "atan2: arguments must be Num");
    return val_nil();
  }
  return val_num(atan2(args[0].n, args[1].n));
}

static Value n_abs_num(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM) { bad_arg(vm, "abs", 0, "Num"); return val_nil(); }
  return val_num(fabs(args[0].n));
}

static Value n_abs_int(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "iabs", 0, "Int"); return val_nil(); }
  if (args[0].i == INT64_MIN) { vm_raise_msg(vm, "fault", "iabs: integer overflow"); return val_nil(); }
  return val_int(args[0].i < 0 ? -args[0].i : args[0].i);
}

static Value n_floor(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM) { bad_arg(vm, "floor", 0, "Num"); return val_nil(); }
  double f = floor(args[0].n);
  if (f < -9.2e18 || f > 9.2e18) { vm_raise_msg(vm, "fault", "floor: out of Int range"); return val_nil(); }
  return val_int((int64_t)f);
}
static Value n_ceil(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM) { bad_arg(vm, "ceil", 0, "Num"); return val_nil(); }
  double f = ceil(args[0].n);
  if (f < -9.2e18 || f > 9.2e18) { vm_raise_msg(vm, "fault", "ceil: out of Int range"); return val_nil(); }
  return val_int((int64_t)f);
}
static Value n_round(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM) { bad_arg(vm, "round", 0, "Num"); return val_nil(); }
  double f = round(args[0].n);
  if (f < -9.2e18 || f > 9.2e18) { vm_raise_msg(vm, "fault", "round: out of Int range"); return val_nil(); }
  return val_int((int64_t)f);
}
static Value n_trunc(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM) { bad_arg(vm, "trunc", 0, "Num"); return val_nil(); }
  double f = trunc(args[0].n);
  if (f < -9.2e18 || f > 9.2e18) { vm_raise_msg(vm, "fault", "trunc: out of Int range"); return val_nil(); }
  return val_int((int64_t)f);
}

static Value n_min_num(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM || args[1].tag != VAL_NUM) {
    vm_raise_msg(vm, "fault", "min: arguments must be Num"); return val_nil();
  }
  return val_num(args[0].n < args[1].n ? args[0].n : args[1].n);
}
static Value n_max_num(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_NUM || args[1].tag != VAL_NUM) {
    vm_raise_msg(vm, "fault", "max: arguments must be Num"); return val_nil();
  }
  return val_num(args[0].n > args[1].n ? args[0].n : args[1].n);
}

/* ---- strings ---------------------------------------------------------- */

static Value n_str_length(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "str_length", 0, "Text"); return val_nil(); }
  return val_int(str_char_count((Str *)args[0].o));
}

static Value n_str_slice(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "str_slice", 0, "Text"); return val_nil(); }
  if (args[1].tag != VAL_INT || args[2].tag != VAL_INT) {
    bad_arg(vm, "str_slice", 1, "Int"); return val_nil();
  }
  Str *s = (Str *)args[0].o;
  int count = str_char_count(s);
  int64_t from = args[1].i, to = args[2].i;
  if (from < 0) from = 0;
  if (to > count) to = count;
  if (to < from) to = from;
  int b0 = str_byte_index(s, (int)from);
  int b1 = str_byte_index(s, (int)to);
  return val_obj(str_new(vm, s->bytes + b0, b1 - b0));
}

static Value n_str_find(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || !arg_is(args, argc, 1, OBJ_STR)) {
    bad_arg(vm, "str_find", 0, "Text"); return val_nil();
  }
  Str *h = (Str *)args[0].o, *n = (Str *)args[1].o;
  if (n->len == 0) return val_int(0);
  for (int i = 0; i + n->len <= h->len; i++) {
    if (memcmp(h->bytes + i, n->bytes, (size_t)n->len) == 0) {
      /* convert byte offset to a code point index */
      int cp = 0;
      for (int j = 0; j < i; j++)
        if (((unsigned char)h->bytes[j] & 0xC0) != 0x80) cp++;
      return val_int(cp);
    }
  }
  return val_int(-1);
}

static Value n_str_replace(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || !arg_is(args, argc, 1, OBJ_STR) ||
      !arg_is(args, argc, 2, OBJ_STR)) {
    bad_arg(vm, "str_replace", 0, "Text"); return val_nil();
  }
  Str *s = (Str *)args[0].o, *from = (Str *)args[1].o, *to = (Str *)args[2].o;
  Buf b;
  buf_init(&b);
  if (from->len == 0) {
    buf_write(&b, s->bytes, (size_t)s->len);
  } else {
    int i = 0;
    while (i < s->len) {
      if (i + from->len <= s->len && memcmp(s->bytes + i, from->bytes, (size_t)from->len) == 0) {
        buf_write(&b, to->bytes, (size_t)to->len);
        i += from->len;
      } else {
        buf_putc(&b, s->bytes[i]);
        i++;
      }
    }
  }
  Str *out = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(out);
}

static Value n_str_split(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || !arg_is(args, argc, 1, OBJ_STR)) {
    bad_arg(vm, "str_split", 0, "Text"); return val_nil();
  }
  Str *s = (Str *)args[0].o, *sep = (Str *)args[1].o;
  List *l = list_new(vm, 4);
  vm_push(vm, val_obj(l)); /* root while allocating pieces */
  if (sep->len == 0) {
    /* split into code points */
    int i = 0;
    while (i < s->len) {
      int cl = 0;
      str_char_at(s, i, &cl);
      Str *piece = str_new(vm, s->bytes + i, cl);
      list_push_value(vm, l, val_obj(piece));
      i += cl;
    }
  } else {
    int start = 0, i = 0;
    while (i < s->len) {
      if (i + sep->len <= s->len && memcmp(s->bytes + i, sep->bytes, (size_t)sep->len) == 0) {
        Str *piece = str_new(vm, s->bytes + start, i - start);
        list_push_value(vm, l, val_obj(piece));
        i += sep->len;
        start = i;
      } else i++;
    }
    Str *piece = str_new(vm, s->bytes + start, s->len - start);
    list_push_value(vm, l, val_obj(piece));
  }
  vm_pop(vm);
  return val_obj(l);
}

static Value n_str_upper(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "str_upper", 0, "Text"); return val_nil(); }
  Str *s = (Str *)args[0].o;
  Buf b;
  buf_init(&b);
  for (int i = 0; i < s->len; i++) {
    char c = s->bytes[i];
    buf_putc(&b, (c >= 'a' && c <= 'z') ? (char)(c - 32) : c);
  }
  Str *out = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(out);
}

static Value n_str_lower(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "str_lower", 0, "Text"); return val_nil(); }
  Str *s = (Str *)args[0].o;
  Buf b;
  buf_init(&b);
  for (int i = 0; i < s->len; i++) {
    char c = s->bytes[i];
    buf_putc(&b, (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c);
  }
  Str *out = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(out);
}

static int is_space(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

static Value n_str_trim(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "str_trim", 0, "Text"); return val_nil(); }
  Str *s = (Str *)args[0].o;
  int a = 0, b = s->len;
  while (a < b && is_space(s->bytes[a])) a++;
  while (b > a && is_space(s->bytes[b - 1])) b--;
  return val_obj(str_new(vm, s->bytes + a, b - a));
}

static Value n_str_starts_with(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || !arg_is(args, argc, 1, OBJ_STR)) {
    bad_arg(vm, "str_starts_with", 0, "Text"); return val_nil();
  }
  Str *s = (Str *)args[0].o, *p = (Str *)args[1].o;
  return val_bool(p->len <= s->len && memcmp(s->bytes, p->bytes, (size_t)p->len) == 0);
}

static Value n_str_ends_with(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || !arg_is(args, argc, 1, OBJ_STR)) {
    bad_arg(vm, "str_ends_with", 0, "Text"); return val_nil();
  }
  Str *s = (Str *)args[0].o, *p = (Str *)args[1].o;
  return val_bool(p->len <= s->len &&
                  memcmp(s->bytes + s->len - p->len, p->bytes, (size_t)p->len) == 0);
}

static Value n_str_join(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_LIST) || !arg_is(args, argc, 1, OBJ_STR)) {
    bad_arg(vm, "str_join", 0, "List"); return val_nil();
  }
  List *l = (List *)args[0].o;
  Str *sep = (Str *)args[1].o;
  Buf b;
  buf_init(&b);
  for (int i = 0; i < l->len; i++) {
    if (i > 0) buf_write(&b, sep->bytes, (size_t)sep->len);
    value_to_text(vm, l->items[i], &b);
  }
  Str *out = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(out);
}

static Value n_str_repeat(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || args[1].tag != VAL_INT) {
    bad_arg(vm, "str_repeat", 0, "Text"); return val_nil();
  }
  Str *s = (Str *)args[0].o;
  int64_t n = args[1].i;
  if (n < 0) { vm_raise_msg(vm, "fault", "str_repeat: count must be >= 0"); return val_nil(); }
  if (n > 10 * 1000 * 1000 || n * (int64_t)s->len > 100 * 1000 * 1000) {
    vm_raise_msg(vm, "fault", "str_repeat: result too large");
    return val_nil();
  }
  Buf b;
  buf_init(&b);
  for (int64_t i = 0; i < n; i++) buf_write(&b, s->bytes, (size_t)s->len);
  Str *out = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(out);
}

static Value n_chr(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "chr", 0, "Int"); return val_nil(); }
  int64_t cp = args[0].i;
  char buf[5];
  int n = 0;
  if (cp < 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
    vm_raise_msg(vm, "fault", "chr: %lld is not a valid code point", (long long)cp);
    return val_nil();
  }
  if (cp < 0x80) { buf[n++] = (char)cp; }
  else if (cp < 0x800) {
    buf[n++] = (char)(0xC0 | (cp >> 6));
    buf[n++] = (char)(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    buf[n++] = (char)(0xE0 | (cp >> 12));
    buf[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
    buf[n++] = (char)(0x80 | (cp & 0x3F));
  } else {
    buf[n++] = (char)(0xF0 | (cp >> 18));
    buf[n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
    buf[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
    buf[n++] = (char)(0x80 | (cp & 0x3F));
  }
  return val_obj(str_new(vm, buf, n));
}

static Value n_ord(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "ord", 0, "Text"); return val_nil(); }
  Str *s = (Str *)args[0].o;
  if (s->len == 0) { vm_raise_msg(vm, "fault", "ord: empty Text"); return val_nil(); }
  unsigned char c = (unsigned char)s->bytes[0];
  int64_t cp;
  if (c < 0x80) cp = c;
  else if ((c & 0xE0) == 0xC0) cp = ((c & 0x1F) << 6) | (s->bytes[1] & 0x3F);
  else if ((c & 0xF0) == 0xE0)
    cp = ((c & 0x0F) << 12) | ((s->bytes[1] & 0x3F) << 6) | (s->bytes[2] & 0x3F);
  else if ((c & 0xF8) == 0xF0)
    cp = ((c & 0x07) << 18) | ((s->bytes[1] & 0x3F) << 12) |
         ((s->bytes[2] & 0x3F) << 6) | (s->bytes[3] & 0x3F);
  else cp = c;
  return val_int(cp);
}

/* ---- collections ------------------------------------------------------ */

static Value n_list_push(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_LIST)) { bad_arg(vm, "list_push", 0, "List"); return val_nil(); }
  list_push_value(vm, (List *)args[0].o, args[1]);
  return args[0];
}

static Value n_list_pop(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_LIST)) { bad_arg(vm, "list_pop", 0, "List"); return val_nil(); }
  List *l = (List *)args[0].o;
  if (l->len == 0) { vm_raise_msg(vm, "fault", "list_pop: list is empty"); return val_nil(); }
  return l->items[--l->len];
}

static Value n_list_insert(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_LIST) || args[1].tag != VAL_INT) {
    bad_arg(vm, "list_insert", 0, "List"); return val_nil();
  }
  List *l = (List *)args[0].o;
  int64_t at = args[1].i;
  if (at < 0 || at > l->len) {
    vm_raise_msg(vm, "fault", "list_insert: index %lld out of bounds (length %d)",
                 (long long)at, l->len);
    return val_nil();
  }
  list_push_value(vm, l, val_nil()); /* grow */
  for (int64_t i = l->len - 1; i > at; i--) l->items[i] = l->items[i - 1];
  l->items[at] = args[2];
  return args[0];
}

static Value n_list_remove_at(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_LIST) || args[1].tag != VAL_INT) {
    bad_arg(vm, "list_remove_at", 0, "List"); return val_nil();
  }
  List *l = (List *)args[0].o;
  int64_t at = args[1].i;
  if (at < 0 || at >= l->len) {
    vm_raise_msg(vm, "fault", "list_remove_at: index %lld out of bounds (length %d)",
                 (long long)at, l->len);
    return val_nil();
  }
  Value v = l->items[at];
  for (int64_t i = at; i < l->len - 1; i++) l->items[i] = l->items[i + 1];
  l->len--;
  return v;
}

static Value n_list_index_of(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_LIST)) { bad_arg(vm, "list_index_of", 0, "List"); return val_nil(); }
  List *l = (List *)args[0].o;
  for (int i = 0; i < l->len; i++)
    if (value_eq(l->items[i], args[1])) return val_int(i);
  return val_int(-1);
}

static Value n_map_keys(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_MAP)) { bad_arg(vm, "map_keys", 0, "Map"); return val_nil(); }
  Map *m = (Map *)args[0].o;
  List *l = list_new(vm, m->len);
  int n = 0;
  for (int i = 0; i < m->cap; i++)
    if (m->state[i] == 1) l->items[n++] = m->keys[i];
  l->len = n;
  return val_obj(l);
}

static Value n_map_values(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_MAP)) { bad_arg(vm, "map_values", 0, "Map"); return val_nil(); }
  Map *m = (Map *)args[0].o;
  List *l = list_new(vm, m->len);
  int n = 0;
  for (int i = 0; i < m->cap; i++)
    if (m->state[i] == 1) l->items[n++] = m->vals[i];
  l->len = n;
  return val_obj(l);
}

static Value n_map_has(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_MAP)) { bad_arg(vm, "map_has", 0, "Map"); return val_nil(); }
  Value out;
  return val_bool(map_get((Map *)args[0].o, args[1], &out));
}

static Value n_map_remove(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_MAP)) { bad_arg(vm, "map_remove", 0, "Map"); return val_nil(); }
  return val_bool(map_delete((Map *)args[0].o, args[1]));
}

/* generic three-way comparison for sorting: -1, 0, 1 */
static Value n_cmp(VM *vm, Value *args, int argc) {
  (void)argc;
  Value a = args[0], b = args[1];
  int c = 0;
  if (a.tag == VAL_INT && b.tag == VAL_INT) c = a.i < b.i ? -1 : a.i > b.i ? 1 : 0;
  else if (a.tag == VAL_NUM && b.tag == VAL_NUM) c = a.n < b.n ? -1 : a.n > b.n ? 1 : 0;
  else if (a.tag == VAL_INT && b.tag == VAL_NUM) c = (double)a.i < b.n ? -1 : (double)a.i > b.n ? 1 : 0;
  else if (a.tag == VAL_NUM && b.tag == VAL_INT) c = a.n < (double)b.i ? -1 : a.n > (double)b.i ? 1 : 0;
  else if (is_obj(a, OBJ_STR) && is_obj(b, OBJ_STR)) {
    Str *x = (Str *)a.o, *y = (Str *)b.o;
    int n = x->len < y->len ? x->len : y->len;
    int r = memcmp(x->bytes, y->bytes, (size_t)n);
    c = r != 0 ? (r < 0 ? -1 : 1) : (x->len < y->len ? -1 : x->len > y->len ? 1 : 0);
  } else {
    vm_raise_msg(vm, "fault", "cmp: cannot compare %s and %s",
                 vm_type_name(vm, a), vm_type_name(vm, b));
    return val_nil();
  }
  return val_int(c);
}

static Value n_eq(VM *vm, Value *args, int argc) {
  (void)vm; (void)argc;
  return val_bool(value_eq(args[0], args[1]));
}

/* ---- io / filesystem / time ------------------------------------------ */

static Value n_read_line(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
  Buf b;
  buf_init(&b);
  int c, got = 0;
  while ((c = fgetc(vm->in)) != EOF) {
    got = 1;
    if (c == '\n') break;
    buf_putc(&b, (char)c);
  }
  if (!got) {
    buf_free(&b);
    vm_raise_msg(vm, "io", "end of input");
    return val_nil();
  }
  if (b.len > 0 && b.data[b.len - 1] == '\r') b.len--, b.data[b.len] = 0;
  Str *s = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  return val_obj(s);
}

static Value n_exit(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_INT) { bad_arg(vm, "exit", 0, "Int"); return val_nil(); }
  vm->exit_requested = 1;
  vm->exit_code = (int)args[0].i;
  fflush(vm->out);
  return val_nil();
}

static Str *read_whole_file(VM *vm, const char *path, int *ok) {
  *ok = 0;
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  Buf b;
  buf_init(&b);
  char tmp[8192];
  size_t n;
  while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) buf_write(&b, tmp, n);
  int bad = ferror(f);
  fclose(f);
  if (bad) { buf_free(&b); return NULL; }
  Str *s = str_new(vm, b.data ? b.data : "", (int)b.len);
  buf_free(&b);
  *ok = 1;
  return s;
}

static Value n_read_file(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "read_file", 0, "Text"); return val_nil(); }
  int ok = 0;
  Str *s = read_whole_file(vm, ((Str *)args[0].o)->bytes, &ok);
  if (!ok) {
    vm_raise_msg(vm, "io", "read_file: cannot read \"%s\"", ((Str *)args[0].o)->bytes);
    return val_nil();
  }
  return val_obj(s);
}

static int write_file_impl(VM *vm, const char *path, const char *data, size_t len, int append) {
  FILE *f = fopen(path, append ? "ab" : "wb");
  if (!f) return 0;
  size_t w = fwrite(data, 1, len, f);
  int bad = (w != len) || ferror(f);
  fclose(f);
  (void)vm;
  return !bad;
}

static Value n_write_file(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || !arg_is(args, argc, 1, OBJ_STR)) {
    bad_arg(vm, "write_file", 0, "Text"); return val_nil();
  }
  Str *p = (Str *)args[0].o, *d = (Str *)args[1].o;
  if (!write_file_impl(vm, p->bytes, d->bytes, (size_t)d->len, 0)) {
    vm_raise_msg(vm, "io", "write_file: cannot write \"%s\"", p->bytes);
  }
  return val_nil();
}

static Value n_append_file(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR) || !arg_is(args, argc, 1, OBJ_STR)) {
    bad_arg(vm, "append_file", 0, "Text"); return val_nil();
  }
  Str *p = (Str *)args[0].o, *d = (Str *)args[1].o;
  if (!write_file_impl(vm, p->bytes, d->bytes, (size_t)d->len, 1)) {
    vm_raise_msg(vm, "io", "append_file: cannot append \"%s\"", p->bytes);
  }
  return val_nil();
}

static Value n_fs_exists(VM *vm, Value *args, int argc) {
  (void)vm; (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_exists", 0, "Text"); return val_nil(); }
  struct stat st;
  return val_bool(stat(((Str *)args[0].o)->bytes, &st) == 0);
}

static Value n_fs_remove(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_remove", 0, "Text"); return val_nil(); }
  const char *p = ((Str *)args[0].o)->bytes;
  if (remove(p) != 0) vm_raise_msg(vm, "io", "fs_remove: cannot remove \"%s\"", p);
  return val_nil();
}

static Value n_fs_mkdir(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_mkdir", 0, "Text"); return val_nil(); }
  const char *p = ((Str *)args[0].o)->bytes;
  if (mkdir(p, 0755) != 0) {
    struct stat st;
    if (!(stat(p, &st) == 0 && S_ISDIR(st.st_mode)))
      vm_raise_msg(vm, "io", "fs_mkdir: cannot create \"%s\"", p);
  }
  return val_nil();
}

static Value n_fs_is_file(VM *vm, Value *args, int argc) {
  (void)vm; (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_is_file", 0, "Text"); return val_nil(); }
  struct stat st;
  return val_bool(stat(((Str *)args[0].o)->bytes, &st) == 0 && S_ISREG(st.st_mode));
}

static Value n_fs_is_dir(VM *vm, Value *args, int argc) {
  (void)vm; (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_is_dir", 0, "Text"); return val_nil(); }
  struct stat st;
  return val_bool(stat(((Str *)args[0].o)->bytes, &st) == 0 && S_ISDIR(st.st_mode));
}

static int cmp_str_names(const void *a, const void *b) {
  return strcmp(*(char *const *)a, *(char *const *)b);
}

static Value n_fs_list(VM *vm, Value *args, int argc) {
  (void)argc;
  if (!arg_is(args, argc, 0, OBJ_STR)) { bad_arg(vm, "fs_list", 0, "Text"); return val_nil(); }
  const char *path = ((Str *)args[0].o)->bytes;
  DIR *d = opendir(path);
  if (!d) {
    vm_raise_msg(vm, "io", "fs_list: cannot open \"%s\"", path);
    return val_nil();
  }
  Vec names;
  vec_init(&names);
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
    vec_push(&names, por_strdup(ent->d_name));
  }
  closedir(d);
  qsort(names.items, (size_t)names.len, sizeof(char *), cmp_str_names);

  List *l = list_new(vm, names.len);
  vm_push(vm, val_obj(l));
  for (int i = 0; i < names.len; i++) {
    Str *s = str_new(vm, (char *)names.items[i], (int)strlen((char *)names.items[i]));
    list_push_value(vm, l, val_obj(s));
    free(names.items[i]);
  }
  vec_free(&names);
  vm_pop(vm);
  return val_obj(l);
}

static Value n_now_ms(VM *vm, Value *args, int argc) {
  (void)vm; (void)args; (void)argc;
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return val_int((int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static Value n_clock_s(VM *vm, Value *args, int argc) {
  (void)vm; (void)args; (void)argc;
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return val_num((double)ts.tv_sec + (double)ts.tv_nsec / 1e9);
}

static Value n_sleep_ms(VM *vm, Value *args, int argc) {
  (void)vm; (void)argc;
  if (args[0].tag != VAL_INT || args[0].i < 0) {
    bad_arg(vm, "sleep_ms", 0, "Int >= 0");
    return val_nil();
  }
  struct timespec ts;
  ts.tv_sec = args[0].i / 1000;
  ts.tv_nsec = (args[0].i % 1000) * 1000000L;
  nanosleep(&ts, NULL);
  return val_nil();
}

static Value n_date_map(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
  time_t t = time(NULL);
  struct tm tmv;
  localtime_r(&t, &tmv);
  Map *m = map_new(vm, 8);
  vm_push(vm, val_obj(m)); /* root while allocating keys */
  struct { const char *k; int v; } fields[] = {
    {"year", tmv.tm_year + 1900}, {"month", tmv.tm_mon + 1}, {"day", tmv.tm_mday},
    {"hour", tmv.tm_hour}, {"minute", tmv.tm_min}, {"second", tmv.tm_sec},
    {"weekday", tmv.tm_wday},
  };
  for (int i = 0; i < 7; i++) {
    Str *k = str_new(vm, fields[i].k, (int)strlen(fields[i].k));
    map_set(vm, m, val_obj(k), val_int(fields[i].v));
    if (vm->has_error) break;
  }
  vm_pop(vm);
  return val_obj(m);
}

/* ---- the registry ----------------------------------------------------- */

/* assert(cond, msg): no-op when cond is true; raises an "assertion"
 * error with "assertion failed: <msg>" otherwise (used by `por test`). */
static Value n_assert(VM *vm, Value *args, int argc) {
  (void)argc;
  if (args[0].tag != VAL_BOOL) {
    bad_arg(vm, "assert", 1, "Bool");
    return val_nil();
  }
  if (args[1].tag != VAL_OBJ || args[1].o->kind != OBJ_STR) {
    bad_arg(vm, "assert", 2, "Text");
    return val_nil();
  }
  if (!args[0].b) {
    Str *m = (Str *)args[1].o;
    vm_raise_msg(vm, "assertion", "assertion failed: %s", m->bytes);
  }
  return val_nil();
}

const NativeEntry *native_core_table(int *count);

static const NativeEntry TABLE[] = {
  /* prelude */
  {"print", n_print, 1},
  {"input", n_input, 1},
  {"len", n_len, 1},
  {"type_of", n_type_of, 1},
  {"to_text", n_to_text, 1},
  {"to_int", n_to_int, 1},
  {"to_num", n_to_num, 1},
  {"assert", n_assert, 2},
  /* math */
  {"sqrt", n_sqrt, 1}, {"sin", n_sin, 1}, {"cos", n_cos, 1}, {"tan", n_tan, 1},
  {"exp", n_exp, 1}, {"log", n_log, 1}, {"pow", n_pow, 2}, {"atan2", n_atan2, 2},
  {"abs_num", n_abs_num, 1}, {"iabs", n_abs_int, 1},
  {"floor", n_floor, 1}, {"ceil", n_ceil, 1}, {"round", n_round, 1},
  {"trunc", n_trunc, 1}, {"min_num", n_min_num, 2}, {"max_num", n_max_num, 2},
  /* strings */
  {"str_length", n_str_length, 1}, {"str_slice", n_str_slice, 3},
  {"str_find", n_str_find, 2}, {"str_replace", n_str_replace, 3},
  {"str_split", n_str_split, 2}, {"str_upper", n_str_upper, 1},
  {"str_lower", n_str_lower, 1}, {"str_trim", n_str_trim, 1},
  {"str_starts_with", n_str_starts_with, 2}, {"str_ends_with", n_str_ends_with, 2},
  {"str_join", n_str_join, 2}, {"str_repeat", n_str_repeat, 2},
  {"chr", n_chr, 1}, {"ord", n_ord, 1},
  /* collections */
  {"list_push", n_list_push, 2}, {"list_pop", n_list_pop, 1},
  {"list_insert", n_list_insert, 3}, {"list_remove_at", n_list_remove_at, 2},
  {"list_index_of", n_list_index_of, 2},
  {"map_keys", n_map_keys, 1}, {"map_values", n_map_values, 1},
  {"map_has", n_map_has, 2}, {"map_remove", n_map_remove, 2},
  {"cmp", n_cmp, 2}, {"eq", n_eq, 2},
  /* io / files / time */
  {"read_line", n_read_line, 0}, {"exit", n_exit, 1},
  {"read_file", n_read_file, 1}, {"write_file", n_write_file, 2},
  {"append_file", n_append_file, 2},
  {"fs_exists", n_fs_exists, 1}, {"fs_remove", n_fs_remove, 1},
  {"fs_mkdir", n_fs_mkdir, 1}, {"fs_is_file", n_fs_is_file, 1},
  {"fs_is_dir", n_fs_is_dir, 1}, {"fs_list", n_fs_list, 1},
  {"now_ms", n_now_ms, 0}, {"clock_s", n_clock_s, 0},
  {"sleep_ms", n_sleep_ms, 1}, {"date_map", n_date_map, 0},
  {NULL, NULL, 0}
};

/* The builtin (core) natives. The full registry is native_find() in
 * ext/runtime.c, which consults this table first and then the natives
 * registered by extensions. */
const NativeEntry *native_core_table(int *count) {
  int n = 0;
  while (TABLE[n].name) n++;
  if (count) *count = n;
  return TABLE;
}
