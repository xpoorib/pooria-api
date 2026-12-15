#ifndef POR_EXT_POORIA_H
#define POR_EXT_POORIA_H
/* POORIA Native API — the public contract between the POORIA runtime and
 * every native extension (stdlib modules, web, database, crypto, async, UI).
 *
 * ARCHITECTURE
 *   An extension is a C11 source file in ext/. It exports one entry point
 *
 *       int por_ext_<name>_register(int abi);
 *
 *   which calls por_register() for each native function it provides.
 *   src/runtime.c calls every entry point once, right before the first VM
 *   exists. A native whose name is never registered fails at call time
 *   with a catchable POORIA "fault" error ("native 'x' is not provided
 *   by this runtime"); extensions never shadow core natives.
 *
 *   The ABI is the runtime's own Value/VM representation (this header is
 *   compiled into the runtime; it is a source-level C API, not a binary
 *   plugin ABI). Value is a 16-byte tagged slot; VM is opaque.
 *
 * ARGUMENT VALIDATION CONTRACT
 *   The VM checks arity before a native runs. The native checks types via
 *   the POR_ARG_* macros (or por_check_* helpers): on mismatch they call
 *   por_throw_msg(vm, "fault", ...) and evaluate to NIL, so the idiomatic
 *   form is
 *
 *       Value x = POR_ARG_INT(vm, argv, argc, 0, "my_native");
 *       if (vm->has_error) return val_nil();   (or check after each arg)
 *
 *   POR_ARG_* call por_throw_msg themselves, so simply `return val_nil()`
 *   when a check fails. `fault` is for bad arguments; `io` for filesystem
 *   and network failures; extensions may use their own kinds.
 *
 * MEMORY CONTRACT
 *   Values are immutable and GC-managed. Arguments are rooted on the VM
 *   stack for the whole call. A fresh object returned to POORIA is rooted
 *   by the caller's stack slot. To hold a fresh object across another
 *   allocation *inside* the same native, park it with por_root() and pop
 *   with por_unroot(n) — or build containers using the vm_push/vm_pop
 *   pattern (see natives.c). Never free a POORIA value; never expose a
 *   raw C pointer to POORIA code (handles are integers, see below).
 *
 * RESOURCE CONTRACT (handles)
 *   Files, sockets, database connections, timers and windows are opaque
 *   C resources referenced from POORIA by an integer handle allocated
 *   with por_handle_alloc(). Handles are 1-based, per-extension ids from
 *   a monotonically increasing counter: a released handle is never reused
 *   for a different live resource, so stale handles are always detected
 *   and rejected with a catchable "fault" error instead of acting on a
 *   freed object. Released handles are tombstoned; extensions clean up
 *   remaining handles through an explicit close function or their
 *   shutdown hook (por_on_shutdown) which the runtime invokes when the VM
 *   is destroyed.
 */
#include <stddef.h>
#include <stdint.h>

/* ABI version agreed with src/runtime.c. Bump when a contract changes. */
#define POR_EXT_ABI 1

#include "value.h"
#include "vm.h"

typedef Value PorValue;
typedef NativeFn PorNativeFn;

/* ---- registration ------------------------------------------------------ */
/* Register one native. `arity` is the exact argument count or -1 to
 * accept any. Returns 0 on success, -1 when the name is already taken
 * (static core native or another extension) or invalid. */
int por_register(const char *name, NativeFn fn, int arity);

/* ---- errors ------------------------------------------------------------ */
/* por_throw_msg raises a POORIA Error (kind + printf-style message) and
 * sets vm->has_error; the native must return nil immediately after. */
void por_throw_msg(VM *vm, const char *kind, const char *fmt, ...);
#define por_has_error(vm) ((vm)->has_error)

/* ---- value constructors ------------------------------------------------ */
/* (val_nil/val_bool/val_int/val_num/val_obj and str_new/list_new/map_new
 * come from value.h; these are the extension conveniences.) */
PorValue por_text(VM *vm, const char *bytes, int len);   /* Text (copied) */
PorValue por_text_z(VM *vm, const char *cstr);
PorValue por_new_list(VM *vm, int cap_hint);
PorValue por_new_map(VM *vm, int cap_hint);

/* ---- argument validation ----------------------------------------------- */
/* Low-level: 1 if argv[i] is in range and matches (tag + optional object
 * kind name "text"/"list"/"map"/"closure"); otherwise throws "fault". */
int por_check_arg(VM *vm, Value *argv, int argc, int i, int tag,
                  const char *objkind, const char *fn, const char *want);

/* One-line checked argument extraction. On failure the macro throws and
 * evaluates to NIL; check por_has_error(vm) after a run of them (each
 * macro is side-effect free when the previous throw already fired). */
#define POR_ARG_INT(vm, argv, argc, i, fn) \
  (por_check_arg((vm), (argv), (argc), (i), VAL_INT, NULL, (fn), "Int") \
     ? (argv)[i] : val_nil())
#define POR_ARG_NUM(vm, argv, argc, i, fn) \
  (por_check_arg((vm), (argv), (argc), (i), VAL_NUM, NULL, (fn), "Num") \
     ? (argv)[i] : val_nil())
#define POR_ARG_BOOL(vm, argv, argc, i, fn) \
  (por_check_arg((vm), (argv), (argc), (i), VAL_BOOL, NULL, (fn), "Bool") \
     ? (argv)[i] : val_nil())
#define POR_ARG_TEXT(vm, argv, argc, i, fn) \
  (por_check_arg((vm), (argv), (argc), (i), VAL_OBJ, "text", (fn), "Text") \
     ? (argv)[i] : val_nil())
#define POR_ARG_LIST(vm, argv, argc, i, fn) \
  (por_check_arg((vm), (argv), (argc), (i), VAL_OBJ, "list", (fn), "List") \
     ? (argv)[i] : val_nil())
#define POR_ARG_MAP(vm, argv, argc, i, fn) \
  (por_check_arg((vm), (argv), (argc), (i), VAL_OBJ, "map", (fn), "Map") \
     ? (argv)[i] : val_nil())

/* Soft helpers for optional/Any-typed args: no throwing. */
int por_is_int(PorValue v);
int por_is_num(PorValue v);   /* Int or Num */
int por_is_bool(PorValue v);
int por_is_text(PorValue v);
int por_is_list(PorValue v);
int por_is_map(PorValue v);
int por_is_nil(PorValue v);
double por_as_num(PorValue v, int *ok);  /* Int widens to Num */
int64_t por_as_int(PorValue v, int *ok); /* Rejects non-integral Num */

/* Text access: borrowed bytes (+ byte length); valid while the argument
 * is on the stack (which is the whole call). NULL when v is not Text. */
const char *por_text_ptr(PorValue v, int *len);
/* NUL-terminated copy for C APIs; caller frees. */
char *por_text_dup(PorValue v, int *len);

/* List / Map / Record accessors. */
int por_list_len(PorValue list);
PorValue por_list_get(PorValue list, int i); /* nil when out of range */
void por_list_add(VM *vm, PorValue list, PorValue v);
int por_map_len(PorValue map);
void por_map_put(VM *vm, PorValue map, PorValue key, PorValue val);
int por_map_get(PorValue map, PorValue key, PorValue *out); /* 1 if present */
PorValue por_map_get_text(VM *vm, PorValue map, const char *key); /* nil if absent */
int por_record_has_field(VM *vm, PorValue rec, const char *field);
PorValue por_record_field(VM *vm, PorValue rec, const char *field, int *ok);

/* ---- GC rooting -------------------------------------------------------- */
/* Park a value in the VM's temporary-root stack while other allocations
 * happen; por_unroot(n) pops n. Returns v for chaining. */
PorValue por_root(VM *vm, PorValue v);
void por_unroot(VM *vm, int n);

/* Register a GC root provider: the runtime calls fn(ud) during marking;
 * the provider must mark every POORIA value it holds via gc_mark_value.
 * Returns an id for por_roots_remove(). Used by the async scheduler,
 * timers, the HTTP server and the UI event loop to keep closures and
 * in-flight values alive while they live in C data structures. */
typedef void (*PorRootProvider)(VM *vm, void *ud);
int por_roots_add(VM *vm, PorRootProvider fn, void *ud);
void por_roots_remove(VM *vm, int id);
void por_root_mark(void *obj); /* gc_mark_value(vm, val_obj(obj)) helper */

/* ---- re-entrant calls: C -> POORIA ------------------------------------ */
/* Call a POORIA callable (closure or native) from C with argc arguments.
 * Returns 0 and stores the result in *out; returns -1 when the call
 * raised an uncaught error, *out is nil and vm->has_error stays set so
 * the caller can inspect vm->error_val / format it with vm_value_string.
 * Safe to call from inside a native (nested interpreter invocation); the
 * callee's frames live above the caller's and unwind completely before
 * this returns. The arguments may be NULL when argc is 0. */
int por_call(VM *vm, PorValue callee, PorValue *args, int argc, PorValue *out);

/* Park the current task: the native calls por_suspend(vm) and returns
 * nil; the interpreter stops at that call with vm->suspended set. Resume
 * with por_resume(vm, slot, result), which installs the native's return
 * value in its callee slot and clears the flag; the next
 * vm_run_suspended() continues the task. The async runtime drives this
 * through tasks.c; user code never calls these directly. */
void por_suspend(VM *vm);
int por_is_suspended(VM *vm);
void por_resume(VM *vm, int callee_slot, PorValue result);

/* Snapshot/restore the VM execution state for task switching (VmSnapshot
 * lives in vm.h; the async runtime uses vm_state_take/put/start/run).
 *   vm_state_take: detach the VM's execution state into *snap (the VM
 *                  keeps a fresh empty state).
 *   vm_state_put:  restore (the snapshot is consumed).
 *   vm_state_start: push callee + args as the first frame of an empty state.
 *   vm_run_suspended: 0 = returned, 2 = suspended, -1 = uncaught error. */

/* ---- handles (resource ownership) -------------------------------------- */
/* Handles are per-slot ids: slot 0..POR_MAX_EXT_SLOTS-1. Within a slot,
 * ids increase monotonically and released ids are tombstoned, so a stale
 * handle is detected, never dereferenced. */
#define POR_MAX_EXT_SLOTS 64
void *por_handle_new(int slot, void *ptr); /* returns (void*)handle id; NULL on OOM/slot busy */
void *por_handle_get(int slot, void *handle);   /* NULL when stale */
void *por_handle_take(int slot, void *handle);  /* removes + returns ptr */
int por_handle_release(int slot, void *handle); /* 1 if released, 0 stale */
int por_handle_count(int slot); /* live handles in the slot */
/* Iterate live handles of a slot: fn gets (ptr, the original handle id). */
void por_handle_each(int slot, void (*fn)(void *ptr, void *handle));
/* Register the closer called for every still-live handle of `slot` when
 * the VM is destroyed. The runtime calls it after POORIA code finished. */
void por_handle_set_closer(int slot, void (*fn)(void *ptr));
/* Shutdown hook: called once when the VM is destroyed, after POORIA code
 * has finished; the extension closes peers, servers, sockets, files. */
typedef void (*PorShutdownFn)(VM *vm);
void por_on_shutdown(VM *vm, PorShutdownFn fn);

/* ---- runtime services -------------------------------------------------- */
int64_t por_now_ms(void);       /* wall clock, ms since epoch */
double por_monotonic(void);     /* monotonic seconds */
void por_sleep_ms(int64_t ms);
/* Request process exit (sets the VM's exit code, unwinds the program). */
void por_request_exit(VM *vm, int code);
/* Interrupt flag: set asynchronously by SIGINT/SIGTERM handlers; long
 * running loops (servers, UI) poll it to shut down gracefully. */
int por_interrupted(void);
void por_set_interrupted(int v);
void por_install_signal_handlers(void);

/* JSON bridge (src/json.c backend). */
char *por_json_encode(VM *vm, PorValue v);               /* malloc'd text */
PorValue por_from_json_text(VM *vm, const char *text, int len); /* raises on bad input */
PorValue por_to_json_text(VM *vm, PorValue v, int pretty);     /* Text */

/* Temporary-free escape hatch: formats any value via the VM canonical
 * printer into a malloc'd string (caller frees). */
char *por_to_string(VM *vm, PorValue v);

/* Library modules are compiled from lib sources (embedded at build
 * time by tools/embed.py); nothing to register here. */

/* Chunked byte buffer: a growable char buffer for natives that build
 * large outputs (HTTP bodies, crypto, JSON) without touching POORIA
 * allocations until the final por_text(). */
typedef struct {
  char *data;
  size_t len, cap;
} PorBuf;
void por_buf_init(PorBuf *b);
void por_buf_free(PorBuf *b);
void por_buf_write(PorBuf *b, const void *p, size_t n);
void por_buf_puts(PorBuf *b, const char *s);
void por_buf_printf(PorBuf *b, const char *fmt, ...);
void por_buf_putc(PorBuf *b, char c);
PorValue por_buf_text(VM *vm, PorBuf *b); /* Text from buffer; buffer kept */

#endif
