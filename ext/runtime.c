#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
/* POORIA Native API runtime: registration, argument validation, value
 * helpers, GC rooting, handles, JSON bridge and extension lifecycle.
 *
 * Every function here is declared in ext/pooria.h and is available to
 * the ext modules.
 */

#include "../src/common.h"
/* runtime.c: extension registry and Native API helpers (see ext/pooria.h) */
#include "../src/vm.h"
#include "../src/json.h"
#include "pooria.h"

#include <math.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <io.h>
#else
#include <unistd.h>
#include <signal.h>
#endif

/* ================= extension registry ================================== */

/* Superset of NativeEntry that preserves storage for registered natives:
 * native_find/native_table return pointers into this table, so entries
 * must stay alive for the whole process. */
typedef struct {
  NativeEntry *entries;
  int len, cap;
} ExtTable;

static ExtTable g_ext;

/* core table exported by natives.c (builtin natives, filled lazily) */
const NativeEntry *native_core_table(int *count);

const NativeEntry *native_find(const char *name) {
  const NativeEntry *core = native_core_table(NULL);
  for (int i = 0; core[i].name; i++)
    if (strcmp(core[i].name, name) == 0) return &core[i];
  for (int i = 0; i < g_ext.len; i++)
    if (strcmp(g_ext.entries[i].name, name) == 0) return &g_ext.entries[i];
  return NULL;
}

int por_register(const char *name, NativeFn fn, int arity) {
  if (!name || !*name || !fn) return -1;
  if (native_find(name)) return -1; /* shadowing is never silent */
  if (g_ext.len == g_ext.cap) {
    g_ext.cap = g_ext.cap ? g_ext.cap * 2 : 64;
    g_ext.entries = por_realloc(g_ext.entries, sizeof(NativeEntry) * (size_t)g_ext.cap);
  }
  g_ext.entries[g_ext.len].name = por_strdup(name);
  g_ext.entries[g_ext.len].fn = fn;
  g_ext.entries[g_ext.len].arity = arity;
  g_ext.len++;
  return 0;
}

const NativeEntry *native_table(int *count) {
  /* kept for ABI compatibility: returns the core table only; the full
   * registry is native_find() (used by the VM and the builtin listing). */
  return native_core_table(count);
}

/* ================= errors =============================================== */

void por_throw_msg(VM *vm, const char *kind, const char *fmt, ...) {
  if (!kind) kind = "error";
  if (!fmt) fmt = "";
  va_list ap, ap2;
  va_start(ap, fmt);
  va_copy(ap2, ap);
  int n = vsnprintf(NULL, 0, fmt, ap);
  if (n < 0) n = 0;
  va_end(ap);
  char *msg = por_alloc((size_t)n + 1);
  vsnprintf(msg, (size_t)n + 1, fmt, ap2);
  va_end(ap2);
  vm_raise_msg(vm, kind, "%s", msg);
  free(msg);
}

/* ================= argument validation ================================= */

int por_check_arg(VM *vm, Value *argv, int argc, int i, int tag,
                  const char *objkind, const char *fn, const char *want) {
  if (i >= argc) {
    por_throw_msg(vm, "fault", "%s: missing argument %d (%s)", fn, i + 1, want);
    return 0;
  }
  Value v = argv[i];
  if (v.tag != tag) {
    por_throw_msg(vm, "fault", "%s: argument %d must be %s, got %s",
                  fn, i + 1, want, vm_type_name(vm, v));
    return 0;
  }
  if (objkind && tag == VAL_OBJ) {
    ObjKind k;
    if (strcmp(objkind, "text") == 0) k = OBJ_STR;
    else if (strcmp(objkind, "list") == 0) k = OBJ_LIST;
    else if (strcmp(objkind, "map") == 0) k = OBJ_MAP;
    else if (strcmp(objkind, "closure") == 0) k = OBJ_CLOSURE;
    else return 1;
    if (v.o->kind != k) {
      por_throw_msg(vm, "fault", "%s: argument %d must be %s, got %s",
                    fn, i + 1, want, vm_type_name(vm, v));
      return 0;
    }
  }
  return 1;
}

int por_is_int(PorValue v) { return v.tag == VAL_INT; }
int por_is_num(PorValue v) { return v.tag == VAL_INT || v.tag == VAL_NUM; }
int por_is_bool(PorValue v) { return v.tag == VAL_BOOL; }
int por_is_text(PorValue v) { return is_obj(v, OBJ_STR); }
int por_is_list(PorValue v) { return is_obj(v, OBJ_LIST); }
int por_is_map(PorValue v) { return is_obj(v, OBJ_MAP); }
int por_is_nil(PorValue v) { return v.tag == VAL_NIL; }

double por_as_num(PorValue v, int *ok) {
  if (ok) *ok = 1;
  if (v.tag == VAL_NUM) return v.n;
  if (v.tag == VAL_INT) return (double)v.i;
  if (ok) *ok = 0;
  return 0.0;
}

int64_t por_as_int(PorValue v, int *ok) {
  if (ok) *ok = 1;
  if (v.tag == VAL_INT) return v.i;
  if (v.tag == VAL_NUM && v.n == floor(v.n) && v.n >= -9.2e18 && v.n <= 9.2e18)
    return (int64_t)v.n;
  if (ok) *ok = 0;
  return 0;
}

/* ================= value helpers ======================================== */

PorValue por_text(VM *vm, const char *bytes, int len) {
  return val_obj((Obj *)str_new(vm, bytes ? bytes : "", len));
}
PorValue por_text_z(VM *vm, const char *cstr) {
  return por_text(vm, cstr ? cstr : "", (int)strlen(cstr ? cstr : ""));
}
PorValue por_new_list(VM *vm, int cap_hint) { return val_obj((Obj *)list_new(vm, cap_hint)); }
PorValue por_new_map(VM *vm, int cap_hint) { return val_obj((Obj *)map_new(vm, cap_hint)); }

const char *por_text_ptr(PorValue v, int *len) {
  if (!is_obj(v, OBJ_STR)) { if (len) *len = 0; return NULL; }
  Str *s = (Str *)v.o;
  if (len) *len = s->len;
  return s->bytes;
}

char *por_text_dup(PorValue v, int *len) {
  if (!is_obj(v, OBJ_STR)) { if (len) *len = 0; return NULL; }
  Str *s = (Str *)v.o;
  if (len) *len = s->len;
  char *out = por_alloc((size_t)s->len + 1);
  if (s->len) memcpy(out, s->bytes, (size_t)s->len);
  out[s->len] = 0;
  return out;
}

int por_list_len(PorValue list) {
  return is_obj(list, OBJ_LIST) ? ((List *)list.o)->len : 0;
}
PorValue por_list_get(PorValue list, int i) {
  if (!is_obj(list, OBJ_LIST)) return val_nil();
  List *l = (List *)list.o;
  if (i < 0 || i >= l->len) return val_nil();
  return l->items[i];
}
void por_list_add(VM *vm, PorValue list, PorValue v) {
  if (is_obj(list, OBJ_LIST)) list_push_value(vm, (List *)list.o, v);
}
int por_map_len(PorValue map) {
  return is_obj(map, OBJ_MAP) ? ((Map *)map.o)->len : 0;
}
void por_map_put(VM *vm, PorValue map, PorValue key, PorValue val) {
  if (is_obj(map, OBJ_MAP)) map_set(vm, (Map *)map.o, key, val);
}
int por_map_get(PorValue map, PorValue key, PorValue *out) {
  if (!is_obj(map, OBJ_MAP)) return 0;
  Value o;
  if (!map_get((Map *)map.o, key, &o)) return 0;
  if (out) *out = o;
  return 1;
}
PorValue por_map_get_text(VM *vm, PorValue map, const char *key) {
  if (!is_obj(map, OBJ_MAP)) return val_nil();
  Str *k = str_new(vm, key, (int)strlen(key));
  Value kk = val_obj((Obj *)k);
  vm_push(vm, kk);
  Value o;
  int found = map_get((Map *)map.o, kk, &o);
  vm_pop(vm);
  return found ? o : val_nil();
}

int por_record_has_field(VM *vm, PorValue rec, const char *field) {
  if (!is_obj(rec, OBJ_REC)) return 0;
  RecordDef *def = &vm->im->records[((Rec *)rec.o)->rec_idx];
  size_t fl = strlen(field);
  for (int i = 0; i < def->nfields; i++)
    if ((size_t)def->field_len[i] == fl && memcmp(def->field_names[i], field, fl) == 0)
      return 1;
  return 0;
}

PorValue por_record_field(VM *vm, PorValue rec, const char *field, int *ok) {
  if (ok) *ok = 0;
  if (!is_obj(rec, OBJ_REC)) return val_nil();
  Rec *r = (Rec *)rec.o;
  RecordDef *def = &vm->im->records[r->rec_idx];
  size_t fl = strlen(field);
  for (int i = 0; i < def->nfields; i++)
    if ((size_t)def->field_len[i] == fl && memcmp(def->field_names[i], field, fl) == 0) {
      if (ok) *ok = 1;
      return r->fields[i];
    }
  return val_nil();
}

/* ================= GC rooting =========================================== */

PorValue por_root(VM *vm, PorValue v) {
  if (vm->n_tmp_roots >= POR_TMP_ROOTS_MAX) {
    /* see root_push() in vm.c: never silently drop a root */
    fprintf(stderr, "pooria: internal error: temporary root stack overflow\n");
    exit(70);
  }
  vm->tmp_roots[vm->n_tmp_roots++] = v;
  return v;
}
void por_unroot(VM *vm, int n) {
  vm->n_tmp_roots -= n;
  if (vm->n_tmp_roots < 0) vm->n_tmp_roots = 0;
}

int por_roots_add(VM *vm, PorRootProvider fn, void *ud) {
  int id = 0;
  vm_roots_add(vm, fn, ud, &id);
  return id;
}
void por_roots_remove(VM *vm, int id) { vm_roots_remove(vm, id); }

/* ================= re-entrant calls ==================================== */

int por_call(VM *vm, PorValue callee, PorValue *args, int argc, PorValue *out) {
  int r = vm_call(vm, callee, args, argc, out);
  return r == 0 ? 0 : -1;
}

/* ================= cooperative suspension ============================== */

/* The native that wants to park its task calls por_suspend(vm); the VM
 * records vm->suspend_slot when it entered the native and the interpreter
 * stops at the suspended call (see vm.c OP_CALL and vm_run_suspended). */
int por_call_slot(Value *argv) { (void)argv; return 0; }
void por_suspend(VM *vm) { vm->suspended = 1; }
int por_is_suspended(VM *vm) { return vm->suspended; }
void por_resume(VM *vm, int callee_slot, PorValue result) {
  if (callee_slot >= 0 && callee_slot < vm->top) {
    vm->stack[callee_slot] = result;
    vm->top = callee_slot + 1;
  }
  vm->suspended = 0;
  vm->suspend_slot = -1;
}

/* ================= handles ============================================== */

typedef struct {
  void *ptr;
  int live;
  int generation;
} HandleEnt;

typedef struct {
  HandleEnt *ents;
  int len, cap;
} HandleSlot;

static HandleSlot g_slots[POR_MAX_EXT_SLOTS];

static size_t handle_index(void *h) {
  uintptr_t v = (uintptr_t)h;
  if (v == 0) return 0;
  return (size_t)v; /* 1-based */
}

void *por_handle_new(int slot, void *ptr) {
  if (slot < 0 || slot >= POR_MAX_EXT_SLOTS || !ptr) return NULL;
  HandleSlot *s = &g_slots[slot];
  for (int i = 0; i < s->len; i++) {
    if (!s->ents[i].live) {
      s->ents[i].ptr = ptr;
      s->ents[i].live = 1;
      s->ents[i].generation++;
      return (void *)(uintptr_t)(((uintptr_t)(i + 1) << 32) | (uint32_t)s->ents[i].generation);
    }
  }
  if (s->len == s->cap) {
    s->cap = s->cap ? s->cap * 2 : 8;
    s->ents = por_realloc(s->ents, sizeof(HandleEnt) * (size_t)s->cap);
  }
  HandleEnt *e = &s->ents[s->len];
  e->ptr = ptr;
  e->live = 1;
  e->generation = 1;
  s->len++;
  return (void *)(uintptr_t)(((uintptr_t)s->len << 32) | 1u);
}

static HandleEnt *handle_lookup(int slot, void *handle) {
  if (slot < 0 || slot >= POR_MAX_EXT_SLOTS) return NULL;
  uintptr_t v = (uintptr_t)handle;
  if (v == 0) return NULL;
  size_t idx = (size_t)(v >> 32);
  uint32_t gen = (uint32_t)(v & 0xffffffffu);
  HandleSlot *s = &g_slots[slot];
  if (idx == 0 || idx > (size_t)s->len) return NULL;
  HandleEnt *e = &s->ents[idx - 1];
  if (!e->live || (uint32_t)e->generation != gen) return NULL;
  return e;
}

void *por_handle_get(int slot, void *handle) {
  HandleEnt *e = handle_lookup(slot, handle);
  return e ? e->ptr : NULL;
}

void *por_handle_take(int slot, void *handle) {
  HandleEnt *e = handle_lookup(slot, handle);
  if (!e) return NULL;
  void *p = e->ptr;
  e->ptr = NULL;
  e->live = 0;
  e->generation++; /* invalidate the released id forever */
  return p;
}

int por_handle_release(int slot, void *handle) {
  return por_handle_take(slot, handle) != NULL;
}

int por_handle_count(int slot) {
  if (slot < 0 || slot >= POR_MAX_EXT_SLOTS) return 0;
  int n = 0;
  HandleSlot *s = &g_slots[slot];
  for (int i = 0; i < s->len; i++) if (s->ents[i].live) n++;
  return n;
}

void por_handle_each(int slot, void (*fn)(void *ptr, void *handle)) {
  if (slot < 0 || slot >= POR_MAX_EXT_SLOTS || !fn) return;
  HandleSlot *s = &g_slots[slot];
  for (int i = 0; i < s->len; i++) {
    if (!s->ents[i].live) continue;
    void *hid = (void *)(uintptr_t)(((uintptr_t)(i + 1) << 32) | (uint32_t)s->ents[i].generation);
    /* take before invoking so the callback can free without re-entering */
    void *ptr = s->ents[i].ptr;
    s->ents[i].ptr = NULL;
    s->ents[i].live = 0;
    s->ents[i].generation++;
    fn(ptr, hid);
  }
}

/* ================= slot closers / shutdown ================================ */

static void (*g_slot_closers[POR_MAX_EXT_SLOTS])(void *);

void por_handle_set_closer(int slot, void (*fn)(void *)) {
  if (slot >= 0 && slot < POR_MAX_EXT_SLOTS) g_slot_closers[slot] = fn;
}

static void runtime_shutdown(VM *vm) {
  (void)vm;
  for (int s = 0; s < POR_MAX_EXT_SLOTS; s++) {
    if (!g_slot_closers[s]) continue;
    HandleSlot *hs = &g_slots[s];
    for (int i = 0; i < hs->len; i++) {
      if (!hs->ents[i].live) continue;
      void *p = hs->ents[i].ptr;
      hs->ents[i].ptr = NULL;
      hs->ents[i].live = 0;
      hs->ents[i].generation++;
      if (p) g_slot_closers[s](p);
    }
  }
}

/* Per-VM registration done by vm_create: the runtime's shutdown hook
 * closes every remaining extension handle (files, sockets, DB connections). */
void por_runtime_vm_init(VM *vm) { vm_on_shutdown(vm, runtime_shutdown); }

/* ================= shutdown hooks ======================================== */

void por_on_shutdown(VM *vm, PorShutdownFn fn) { vm_on_shutdown(vm, fn); }

/* ================= runtime services ===================================== */

int64_t por_now_ms(void) {
  struct timespec ts;
  timespec_get(&ts, TIME_UTC);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

double por_monotonic(void) {
#ifdef _WIN32
  LARGE_INTEGER f, c;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&c);
  return (double)c.QuadPart / (double)f.QuadPart;
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
}

void por_sleep_ms(int64_t ms) {
  if (ms <= 0) return;
#ifdef _WIN32
  Sleep((DWORD)ms);
#else
  struct timespec ts;
  ts.tv_sec = ms / 1000;
  ts.tv_nsec = (ms % 1000) * 1000000L;
  nanosleep(&ts, NULL);
#endif
}

void por_request_exit(VM *vm, int code) {
  vm->exit_requested = 1;
  vm->exit_code = code;
  fflush(vm->out);
}

static volatile int g_interrupted = 0;
int por_interrupted(void) { return g_interrupted; }
void por_set_interrupted(int v) { g_interrupted = v; }

#ifndef _WIN32
static void on_signal(int sig) {
  (void)sig;
  g_interrupted = 1;
}
#endif
void por_install_signal_handlers(void) {
#ifndef _WIN32
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_signal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGTERM, &sa, NULL);
#endif
}

/* ================= JSON bridge ========================================== */

static Json *value_to_json(VM *vm, Value v, int depth) {
  if (depth > 64) return json_str("...");
  switch (v.tag) {
    case VAL_NIL: return json_new(JSON_NULL);
    case VAL_BOOL: return json_bool(v.b);
    case VAL_INT: {
      /* integers beyond 2^53 must not lose precision in JSON */
      Json *j = json_num((double)v.i);
      return j;
    }
    case VAL_NUM: return json_num(v.n);
    case VAL_OBJ:
      switch (v.o->kind) {
        case OBJ_STR: return json_str(((Str *)v.o)->bytes);
        case OBJ_LIST: {
          List *l = (List *)v.o;
          Json *a = json_arr();
          for (int i = 0; i < l->len; i++) json_arr_push(a, value_to_json(vm, l->items[i], depth + 1));
          return a;
        }
        case OBJ_MAP: {
          Map *m = (Map *)v.o;
          Json *o = json_obj();
          char keybuf[64];
          for (int i = 0; i < m->cap; i++) {
            if (m->state[i] != 1) continue;
            Value k = m->keys[i];
            const char *ks;
            if (is_obj(k, OBJ_STR)) ks = ((Str *)k.o)->bytes;
            else { int b = snprintf(keybuf, sizeof keybuf, "%lld", (long long)k.i); (void)b; ks = keybuf; }
            json_obj_set(o, ks, value_to_json(vm, m->vals[i], depth + 1));
            if (!is_obj(k, OBJ_STR)) {
              /* keybuf reused; json_obj_set copies the key */
            }
          }
          return o;
        }
        case OBJ_ERROR: {
          ErrObj *e = (ErrObj *)v.o;
          Json *o = json_obj();
          json_obj_set(o, "message", value_to_json(vm, e->message, depth + 1));
          json_obj_set(o, "kind", value_to_json(vm, e->kind, depth + 1));
          return o;
        }
        default: break;
      }
      break;
  }
  /* fall back to canonical text */
  char *s = vm_value_string(vm, v);
  Json *j = json_str(s);
  free(s);
  return j;
}

char *por_json_encode(VM *vm, PorValue v) {
  Json *j = value_to_json(vm, v, 0);
  char *out = json_dump(j, 0);
  json_free(j);
  return out;
}

static Value json_to_value(VM *vm, const Json *j, int depth,
                           Value *root_slot_guard, int *ok) {
  (void)root_slot_guard;
  if (!j || depth > 64) { *ok = 0; return val_nil(); }
  switch (j->kind) {
    case JSON_NULL: return val_nil();
    case JSON_BOOL: return val_bool(j->u.b);
    case JSON_NUM: {
      double d = j->u.num;
      if (d == floor(d) && d >= -9.2e18 && d <= 9.2e18) return val_int((int64_t)d);
      return val_num(d);
    }
    case JSON_STR: return val_obj((Obj *)str_new(vm, j->u.str ? j->u.str : "", (int)strlen(j->u.str ? j->u.str : "")));
    case JSON_ARR: {
      List *l = list_new(vm, j->u.arr.len > 0 ? j->u.arr.len : 4);
      vm_push(vm, val_obj((Obj *)l));
      for (int i = 0; i < j->u.arr.len; i++) {
        Value e = json_to_value(vm, j->u.arr.items[i], depth + 1, NULL, ok);
        if (!*ok) { vm_pop(vm); return val_nil(); }
        list_push_value(vm, l, e);
      }
      vm_pop(vm);
      return val_obj((Obj *)l);
    }
    case JSON_OBJ: {
      Map *m = map_new(vm, j->u.obj.len > 0 ? j->u.obj.len : 4);
      vm_push(vm, val_obj((Obj *)m));
      for (int i = 0; i < j->u.obj.len; i++) {
        Str *k = str_new(vm, j->u.obj.keys[i], (int)strlen(j->u.obj.keys[i]));
        vm_push(vm, val_obj((Obj *)k));
        Value e = json_to_value(vm, j->u.obj.vals[i], depth + 1, NULL, ok);
        Value kk = vm_pop(vm);
        if (!*ok) { vm_pop(vm); return val_nil(); }
        map_set(vm, m, kk, e);
        if (vm->has_error) { vm_pop(vm); *ok = 0; return val_nil(); }
      }
      vm_pop(vm);
      return val_obj((Obj *)m);
    }
  }
  *ok = 0;
  return val_nil();
}

PorValue por_from_json_text(VM *vm, const char *text, int len) {
  char err[256] = "";
  Json *j = json_parse(text, len > 0 ? (size_t)len : strlen(text), err, sizeof err);
  if (!j) {
    vm_raise_msg(vm, "fault", "json: %s", err[0] ? err : "parse error");
    return val_nil();
  }
  int ok = 1;
  Value v = json_to_value(vm, j, 0, NULL, &ok);
  json_free(j);
  if (!ok) {
    vm_raise_msg(vm, "fault", "json: nesting or value out of range");
    return val_nil();
  }
  return v;
}

PorValue por_to_json_text(VM *vm, PorValue v, int pretty) {
  Json *j = value_to_json(vm, v, 0);
  char *out = json_dump(j, pretty);
  json_free(j);
  Value r = val_obj((Obj *)str_new(vm, out ? out : "null", (int)strlen(out ? out : "null")));
  free(out);
  return r;
}

char *por_to_string(VM *vm, PorValue v) { return vm_value_string(vm, v); }

/* ================= buffer =============================================== */

void por_buf_init(PorBuf *b) { b->data = NULL; b->len = b->cap = 0; }
void por_buf_free(PorBuf *b) { free(b->data); b->data = NULL; b->len = b->cap = 0; }
void por_buf_write(PorBuf *b, const void *p, size_t n) {
  if (b->len + n + 1 > b->cap) {
    size_t nc = b->cap ? b->cap * 2 : 64;
    while (nc < b->len + n + 1) nc *= 2;
    b->data = por_realloc(b->data, nc);
    b->cap = nc;
  }
  if (n) memcpy(b->data + b->len, p, n);
  b->len += n;
  b->data[b->len] = 0;
}
void por_buf_puts(PorBuf *b, const char *s) { if (s) por_buf_write(b, s, strlen(s)); }
void por_buf_putc(PorBuf *b, char c) { por_buf_write(b, &c, 1); }
void por_buf_printf(PorBuf *b, const char *fmt, ...) {
  if (!fmt) return;
  va_list ap, ap2;
  va_start(ap, fmt);
  va_copy(ap2, ap);
  int n = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (n > 0) {
    char *tmp = por_alloc((size_t)n + 1);
    vsnprintf(tmp, (size_t)n + 1, fmt, ap2);
    por_buf_write(b, tmp, (size_t)n);
    free(tmp);
  }
  va_end(ap2);
}
PorValue por_buf_text(VM *vm, PorBuf *b) {
  return por_text(vm, b->data ? b->data : "", (int)b->len);
}

/* ================= lifecycle ============================================ */

/* Declared by each extension (weak so unused builds still link). */
#ifdef __GNUC__
#define POR_WEAK __attribute__((weak))
#else
#define POR_WEAK
#endif

int por_ext_runtime_register(int abi) { return abi == POR_EXT_ABI ? 0 : -1; }

static Value n_ext_count(VM *vm, Value *args, int argc) {
  (void)vm; (void)args; (void)argc;
  return val_int(g_ext.len);
}

/* ---- JSON bridge --------------------------------------------------------- */

static Value n_json_encode(VM *vm, Value *args, int argc) {
  if (argc < 1) { por_throw_msg(vm, "fault", "json_encode: expected 1 argument"); return val_nil(); }
  char *out = por_json_encode(vm, args[0]);
  Value r = val_obj((Obj *)str_new(vm, out ? out : "null", (int)strlen(out ? out : "null")));
  free(out);
  return r;
}

static Value n_json_encode_pretty(VM *vm, Value *args, int argc) {
  if (argc < 1) { por_throw_msg(vm, "fault", "json_encode_pretty: expected 1 argument"); return val_nil(); }
  return por_to_json_text(vm, args[0], 1);
}

static Value n_json_decode(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_TEXT(vm, args, argc, 0, "json_decode");
  if (vm->has_error) return val_nil();
  Str *s = (Str *)tv.o;
  return por_from_json_text(vm, s->bytes, s->len);
}

/* URL encoding / decoding (RFC 3986: unreserved = A-Z a-z 0-9 - . _ ~). */
static int is_unreserved(unsigned char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
         c == '-' || c == '.' || c == '_' || c == '~';
}

static Value n_url_encode(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_TEXT(vm, args, argc, 0, "url_encode");
  if (vm->has_error) return val_nil();
  Str *s = (Str *)tv.o;
  Buf b;
  buf_init(&b);
  for (int i = 0; i < s->len; i++) {
    unsigned char c = (unsigned char)s->bytes[i];
    if (is_unreserved(c)) buf_putc(&b, (char)c);
    else { char h[4]; snprintf(h, sizeof h, "%%%02X", c); buf_puts(&b, h); }
  }
  Value r = val_obj((Obj *)str_new(vm, b.data ? b.data : "", (int)b.len));
  buf_free(&b);
  return r;
}

static int hexval(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static Value n_url_decode(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_TEXT(vm, args, argc, 0, "url_decode");
  if (vm->has_error) return val_nil();
  Str *s = (Str *)tv.o;
  Buf b;
  buf_init(&b);
  for (int i = 0; i < s->len; i++) {
    char c = s->bytes[i];
    if (c == '+') { buf_putc(&b, ' '); continue; }
    if (c == '%' && i + 2 < s->len) {
      int h = hexval((unsigned char)s->bytes[i + 1]);
      int l = hexval((unsigned char)s->bytes[i + 2]);
      if (h >= 0 && l >= 0) {
        buf_putc(&b, (char)((h << 4) | l));
        i += 2;
        continue;
      }
    }
    buf_putc(&b, c);
  }
  Value r = val_obj((Obj *)str_new(vm, b.data ? b.data : "", (int)b.len));
  buf_free(&b);
  return r;
}


static Value n_error_make(VM *vm, Value *args, int argc) {
  Value kv = POR_ARG_TEXT(vm, args, argc, 0, "error_make");
  if (vm->has_error) return val_nil();
  Value mv = POR_ARG_TEXT(vm, args, argc, 1, "error_make");
  if (vm->has_error) return val_nil();
  ErrObj *e = error_new(vm, mv, kv);
  return val_obj((Obj *)e);
}

static Value n_error_kind(VM *vm, Value *args, int argc) {
  if (argc < 1 || !is_obj(args[0], OBJ_ERROR)) {
    vm_raise_msg(vm, "fault", "error_kind: expected Error");
    return val_nil();
  }
  ErrObj *e = (ErrObj *)args[0].o;
  return e->kind;
}

static Value n_error_message(VM *vm, Value *args, int argc) {
  (void)argc;
  if (argc < 1 || !is_obj(args[0], OBJ_ERROR)) {
    vm_raise_msg(vm, "fault", "error_message: expected Error");
    return val_nil();
  }
  ErrObj *e = (ErrObj *)args[0].o;
  return e->message;
}

void por_runtime_init(void) {
  if (g_ext.entries) return; /* idempotent */
  g_ext.len = 0;
  g_ext.cap = 0;
  por_ext_runtime_register(POR_EXT_ABI);
  por_register("extension_count", n_ext_count, -1);
  por_register("json_encode", n_json_encode, 1);
  por_register("json_encode_pretty", n_json_encode_pretty, 1);
  por_register("json_decode", n_json_decode, 1);
  por_register("url_encode", n_url_encode, 1);
  por_register("url_decode", n_url_decode, 1);
  por_register("error_make", n_error_make, 2);
  por_register("error_kind", n_error_kind, 1);
  por_register("error_message", n_error_message, 1);
#ifdef POR_EXT_FS
  int por_ext_fs_register(int); por_ext_fs_register(POR_EXT_ABI);
#endif
#ifdef POR_EXT_NET
  int por_ext_net_register(int); por_ext_net_register(POR_EXT_ABI);
#endif
#ifdef POR_EXT_SQLITE
  { extern int por_ext_db_register(int); por_ext_db_register(POR_EXT_ABI); }
#endif
  { extern int por_ext_pooriadb_register(int); por_ext_pooriadb_register(POR_EXT_ABI); }
  { extern int por_ext_sem_register(int); por_ext_sem_register(POR_EXT_ABI); }
#ifdef POR_EXT_TLS
  { extern int por_ext_crypto_register(int); por_ext_crypto_register(POR_EXT_ABI); }
#endif
  { extern int por_ext_net_register(int); por_ext_net_register(POR_EXT_ABI); }
  { extern int por_ext_web_register(int); por_ext_web_register(POR_EXT_ABI); }
  { extern int por_ext_ui_register(int); por_ext_ui_register(POR_EXT_ABI); }
  { extern int por_ext_async_register(int); por_ext_async_register(POR_EXT_ABI); }
  { extern int por_ext_sys_register(int); por_ext_sys_register(POR_EXT_ABI); }
  (void)handle_index;
}
