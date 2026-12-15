#ifndef POR_VM_H
#define POR_VM_H
/* POORIA virtual machine: stack machine with call frames, closures,
 * per-frame exception handlers and a custom error propagation system. */

#include "value.h"

#define VM_MAX_FRAMES 1024
#define VM_MAX_TRIES 128
#define VM_STACK_MAX (1u << 20)

typedef struct {
  int handler;      /* absolute ip of the rescue block */
  int stack_top;    /* operand stack height when the handler was installed */
} TryMark;

typedef struct {
  Proto *proto;
  Closure *cl;      /* closure being executed (NULL only before first call) */
  ModuleObj *mod;
  int ip;
  int base;         /* stack index of local slot 0 (first argument) */
  int ret_slot;     /* stack index of the callee slot (base - 1) */
  int ret_ip;       /* caller's ip after the call (for stack traces) */
  TryMark tries[VM_MAX_TRIES];
  int ntries;
} Frame;

#define POR_TMP_ROOTS_MAX 64

struct VM {
  Image *im;
  Value *stack;
  int stack_cap, top;
  Frame *frames;
  int nframes, frames_cap;
  int start_depth;        /* frame count owned by the embedder (REPL) */

  Obj *objects;
  size_t bytes_alloc, next_gc;
  int gc_stress; /* POR_GC_STRESS: collect on every allocation */
  int no_trace;  /* suppress the uncaught-error stderr trace (por test) */
  /* temporary GC roots for native/VM code that holds a fresh object in a
   * C variable across another allocation (see gc.c mark_roots) */
  Value tmp_roots[POR_TMP_ROOTS_MAX];
  int n_tmp_roots;

  int has_error;
  Value error_val;

  ModuleObj **mod_objs;
  int n_mods;

  FILE *in, *out;
  int exit_requested, exit_code;

  /* ---- extension/async runtime support ------------------------------ */
  int suspended;        /* a native parked the current task (por_suspend) */
  int suspend_slot;     /* stack index of the parked native's callee slot */
  struct { void (*fn)(VM *, void *); void *ud; int id; } *root_provs;
  int n_root_provs, root_provs_cap, next_root_id;
  int ext_inited;
  void (*shutdown_fns[16])(VM *);
  int n_shutdown_fns;
};

typedef struct {
  Value *stack;
  int stack_cap, top;
  Frame *frames;
  int nframes, frames_cap;
  int has_error;
  Value error_val;
  int suspended, suspend_slot;
} VmSnapshot;

typedef struct {
  const char *name;
  NativeFn fn;
  int arity;        /* -1 = variadic */
} NativeEntry;

const NativeEntry *native_find(const char *name);
const NativeEntry *native_table(int *count);

VM *vm_create(Image *im, char **err);
void vm_destroy(VM *vm);

/* Run every module init proto in image order (a complete program).
 * Returns 0 on success; on uncaught error returns -1 and *err is set
 * to a malloc'd message (the VM has already printed the stack trace). */
int vm_run_program(VM *vm, char **err);

/* Run a single proto as a 0-argument call inside a module (REPL). */
int vm_run_snippet(VM *vm, int module_idx, int proto_idx, char **err);

/* Grow a module's global table (REPL adds globals across snippets). */
int vm_ensure_globals(VM *vm, int module_idx, int n_globals, char **err);

/* ---- extension / re-entrant runtime services -------------------------- */
/* GC root providers: fn(vm, ud) runs on every collection and must mark
 * every POORIA value it owns (gc_mark_value). Returns a root id. */
void vm_roots_add(VM *vm, void (*fn)(VM *, void *), void *ud, int *out_id);
void vm_roots_remove(VM *vm, int id);

/* Call a POORIA callable (closure or native) from C. 0 = ok (*out set),
 * -1 = uncaught error (vm->has_error stays set), 1 = the callee suspended
 * (state left parked; only used by the async runtime). */
int vm_call(VM *vm, Value callee, Value *args, int argc, Value *out);

/* Task-state switching for the async runtime (see docs/async-runtime.md).
 * take: detach the VM's execution state; put: restore (consumes snap).
 * start: push a callable + args as the first frame of an empty state.
 * run: 0 = returned (result at stack top), 2 = suspended, -1 = error.
 * resume: complete the parked native call with `result`. */
void vm_state_take(VM *vm, VmSnapshot *snap);
void vm_state_put(VM *vm, VmSnapshot *snap);
void vm_state_free(VmSnapshot *snap);
void vm_state_start(VM *vm, Value callee, Value *args, int argc);
int vm_run_suspended(VM *vm);
void vm_state_resume(VM *vm, Value result);
void vm_snapshot_mark(VM *vm, const VmSnapshot *snap);

/* Shutdown hooks (run when the VM is destroyed). */
void vm_on_shutdown(VM *vm, void (*fn)(VM *));

/* Stack access for natives that build containers incrementally
 * (a container must be on the stack while further objects are allocated,
 * so the collector can reach it). */
void vm_push(VM *vm, Value v);
Value vm_pop(VM *vm);

/* Error raising (used by the interpreter loop and natives). */
void vm_raise(VM *vm, Value err);
void vm_raise_msg(VM *vm, const char *kind, const char *fmt, ...);

/* Format any value canonically into a malloc'd string. */
char *vm_value_string(VM *vm, Value v);

/* Runtime type name of a value ("Int", "Text", record name, ...). */
const char *vm_type_name(VM *vm, Value v);

#endif
