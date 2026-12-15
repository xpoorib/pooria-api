/* POORIA Async Runtime — cooperative task scheduler on a single VM.
 *
 * DESIGN (docs/async-runtime.md is the normative description):
 *
 *   A Task owns a full VM execution snapshot (VmSnapshot: operand stack +
 *   call frames). Tasks are created from a POORIA callable and run by the
 *   scheduler, which swaps snapshots in and out of the one VM:
 *
 *       take(main) -> put(task) -> vm_run_suspended() -> take(task) -> put(main)
 *
 *   A task yields when a native calls por_suspend(vm). The suspension
 *   point is always a native call: Async.sleep / Async.yield / channel
 *   send+recv / Async.await. Everything between suspensions runs without
 *   preemption (cooperative scheduling, FIFO ready queue, timers by
 *   monotonic deadline). There is no hidden parallelism: one VM, one OS
 *   thread, deterministic ordering.
 *
 *   Resuming a parked task installs the completing value as the native
 *   call's return value (vm_state_resume) and runs the snapshot until the
 *   next yield or completion.
 *
 *   Errors: an uncaught error in a task marks it FAILED and stores the
 *   error; awaiting a failed task re-raises that error in the awaiter.
 *
 *   GC: while a task is parked, its snapshot lives in C memory, so the
 *   scheduler registers a root provider that marks every task snapshot,
 *   every channel buffer, and the parked main snapshot during switches.
 *
 *   Cancellation is cooperative: a cancelled task fails with a "cancelled"
 *   error at its next wake-up; a task that never yields cannot be
 *   interrupted (documented, not hidden).
 */
#include "pooria.h"
#include "../src/common.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- data model --------------------------------------------------------- */

typedef enum {
  TASK_READY = 0, /* queued for a quantum */
  TASK_SLEEPING,  /* parked on the timer list until wake_at */
  TASK_WAITING,   /* parked on a channel wait list or on a join */
  TASK_DONE,      /* completed successfully (result valid) */
  TASK_FAILED     /* uncaught error (error valid) */
} TaskState;

typedef enum { WAIT_NONE = 0, WAIT_CHANNEL, WAIT_JOIN } WaitKind;

typedef struct Task Task;
typedef struct Channel Channel;

typedef struct Waiter {
  Task *task;
  struct Waiter *next;
} Waiter;

struct Channel {
  Value *items;
  int len, cap;
  int closed;
  Waiter *recv_waiters;
  Waiter *send_waiters;
  Channel *next; /* global channel list (GC marking) */
};

struct Task {
  int id;
  TaskState state;
  int suspended;  /* snapshot is parked at a native call */
  VmSnapshot snap;
  WaitKind wait_kind;
  Channel *wait_channel;
  Task *join_target;
  double wake_at;
  Value resume_value; /* value to install into the parked native call */
  int resume_is_error;
  Value resume_error;
  int cancel_requested;
  int yield_now;
  int delay_ms;        /* Async.after: sleep first, then call body */
  Value body;          /* callable for Async.after tasks */
  Value result;
  Value error;
  int detached;
  Task *qnext;         /* ready queue / timer list link */
  Task *all_next;      /* all-tasks list */
};

typedef struct TimerCb {
  double wake_at;
  Value closure;
  struct TimerCb *next;
} TimerCb;

typedef struct {
  int inited;
  Task *ready_head, *ready_tail;
  Task *timers;
  Task *all;
  TimerCb *timers_cb;
  Channel *channels;
  int next_id, current_id, root_id, root_id2;
  int next_timer_id;
  VM *vm;
  VmSnapshot *parked_main; /* main state detached while a task or loop runs */
  int run_count;
} Sched;

static Sched g;

#define SLOT_TASK 10
#define SLOT_CHANNEL 11

/* ---- ready queue -------------------------------------------------------- */

static void ready_push(Task *t) {
  t->qnext = NULL;
  if (g.ready_tail) g.ready_tail->qnext = t;
  else g.ready_head = t;
  g.ready_tail = t;
}

static Task *ready_pop(void) {
  Task *t = g.ready_head;
  if (!t) return NULL;
  g.ready_head = t->qnext;
  if (!g.ready_head) g.ready_tail = NULL;
  t->qnext = NULL;
  return t;
}

static void timer_add(Task *t) {
  t->qnext = g.timers;
  g.timers = t;
}

static Task *timer_due(double now) {
  Task *best = NULL;
  for (Task *t = g.timers; t; t = t->qnext)
    if (t->wake_at <= now && (!best || t->wake_at < best->wake_at)) best = t;
  if (!best) return NULL;
  Task **l = &g.timers;
  while (*l && *l != best) l = &(*l)->qnext;
  if (*l) *l = best->qnext;
  best->qnext = NULL;
  return best;
}

/* ---- GC rooting ---------------------------------------------------------- */

static void sched_mark(VM *vm, void *ud) {
  (void)ud;
  if (vm != g.vm) return;
  if (g.parked_main) vm_snapshot_mark(vm, g.parked_main);
  for (Task *t = g.all; t; t = t->all_next) {
    vm_snapshot_mark(vm, &t->snap);
    if (t->state == TASK_DONE) gc_mark_value(vm, t->result);
    if (t->state == TASK_FAILED)
      gc_mark_value(vm, t->resume_is_error ? t->resume_error : t->error);
    if (t->resume_is_error) gc_mark_value(vm, t->resume_error);
    else gc_mark_value(vm, t->resume_value);
    if (!is_nil(t->body)) gc_mark_value(vm, t->body);
  }
  for (Channel *c = g.channels; c; c = c->next)
    for (int i = 0; i < c->len; i++) gc_mark_value(vm, c->items[i]);
  for (TimerCb *tc = g.timers_cb; tc; tc = tc->next) gc_mark_value(vm, tc->closure);
}

/* ---- channels ------------------------------------------------------------ */

static Channel *channel_new(void) {
  Channel *c = por_calloc(1, sizeof *c);
  c->cap = 16;
  c->items = por_calloc((size_t)c->cap, sizeof(Value));
  c->next = g.channels;
  g.channels = c;
  return c;
}

static void channel_destroy(Channel *c) {
  Channel **l = &g.channels;
  while (*l && *l != c) l = &(*l)->next;
  if (*l) *l = c->next;
  free(c->items);
  while (c->recv_waiters) { Waiter *w = c->recv_waiters; c->recv_waiters = w->next; free(w); }
  while (c->send_waiters) { Waiter *w = c->send_waiters; c->send_waiters = w->next; free(w); }
  free(c);
}

static int channel_push(Channel *c, Value v) {
  if (c->len == c->cap) {
    c->cap *= 2;
    c->items = por_realloc(c->items, sizeof(Value) * (size_t)c->cap);
  }
  c->items[c->len++] = v;
  return 1;
}

static int channel_pop(Channel *c, Value *out) {
  if (c->len == 0) return 0;
  *out = c->items[0];
  memmove(c->items, c->items + 1, sizeof(Value) * (size_t)(c->len - 1));
  c->len--;
  return 1;
}

static void waiter_add(Waiter **head, Task *t) {
  Waiter *w = por_calloc(1, sizeof *w);
  w->task = t;
  w->next = NULL;
  while (*head) head = &(*head)->next;
  *head = w;
}

static Task *waiter_pop(Waiter **head) {
  Waiter *w = *head;
  if (!w) return NULL;
  *head = w->next;
  Task *t = w->task;
  free(w);
  return t;
}

/* Queue a task for a quantum with a value delivered into its parked call. */
static void task_wake(Task *t, Value value, int is_error) {
  if (t->cancel_requested && !is_error) {
    is_error = 1;
    value = val_obj((Obj *)str_new(g.vm, "cancelled", 9));
  }
  t->resume_value = is_error ? val_nil() : value;
  t->resume_is_error = is_error;
  t->resume_error = is_error ? value : val_nil();
  t->state = TASK_READY;
  t->wait_kind = WAIT_NONE;
  t->wait_channel = NULL;
  t->join_target = NULL;
  ready_push(t);
}

static void task_wake_error_text(Task *t, const char *msg, const char *kind) {
  VM *vm = g.vm;
  Str *m = str_new(vm, msg, (int)strlen(msg));
  Value mv = val_obj((Obj *)m);
  por_root(vm, mv);
  Str *k = str_new(vm, kind, (int)strlen(kind));
  Value kv = val_obj((Obj *)k);
  ErrObj *e = error_new(vm, mv, kv);
  por_unroot(vm, 1);
  task_wake(t, val_obj((Obj *)e), 1);
}

/* ---- task lifecycle ------------------------------------------------------ */

static void all_add(Task *t) {
  t->all_next = g.all;
  g.all = t;
}

static void all_remove(Task *t) {
  Task **l = &g.all;
  while (*l && *l != t) l = &(*l)->all_next;
  if (*l) *l = t->all_next;
  t->all_next = NULL;
}

static Task *task_find(int id) {
  for (Task *t = g.all; t; t = t->all_next)
    if (t->id == id) return t;
  return NULL;
}

static Task *current_task(void) {
  if (g.current_id <= 0) return NULL;
  return task_find(g.current_id);
}

/* Spawn a task from a callable. Must be called while the VM's current
 * state is the caller's (main or a task quantum). */
static Task *task_spawn(VM *vm, Value callee, Value *args, int argc) {
  Task *t = por_calloc(1, sizeof *t);
  t->id = ++g.next_id;
  t->state = TASK_READY;
  t->result = val_nil();
  t->error = val_nil();
  t->resume_value = val_nil();
  t->resume_error = val_nil();
  t->body = val_nil();
  t->qnext = NULL;
  t->all_next = NULL;
  all_add(t);

  /* Run the call setup in a scratch VM state, then store that state in
   * the task and restore the caller's state. */
  VmSnapshot saved;
  vm_state_take(vm, &saved);
  vm_state_start(vm, callee, args, argc);
  if (vm->has_error) {
    Value err = vm->error_val;
    vm_state_take(vm, &t->snap);
    vm_state_put(vm, &saved);
    t->state = TASK_FAILED;
    t->error = err;
    t->snap.has_error = 0;
    return t;
  }
  if (vm->suspended) {
    /* native body suspended synchronously (e.g. Async.sleep as the body) */
    t->suspended = 1;
    t->state = TASK_READY;
    /* it has no waiter yet: when scheduled, it resumes with nil after the
     * suspended call completes immediately. Keep it ready. */
  }
  vm_state_take(vm, &t->snap);
  vm_state_put(vm, &saved);
  return t;
}

/* Deliver every task parked on join_target == target. */
static void wake_joiners(Task *target, Value result, Value error, int failed) {
  for (Task *w = g.all; w; w = w->all_next) {
    if (w == target || w->wait_kind != WAIT_JOIN || w->join_target != target) continue;
    if (w->state != TASK_WAITING) continue;
    if (failed) task_wake(w, error, 1);
    else task_wake(w, result, 0);
  }
}

static void task_complete(VM *vm, Task *t, Value result, Value error, int failed) {
  (void)vm;
  t->state = failed ? TASK_FAILED : TASK_DONE;
  if (failed) { t->error = error; t->result = val_nil(); }
  else { t->result = result; t->error = val_nil(); }
  t->suspended = 0;
  wake_joiners(t, t->result, t->error, failed);
  if (t->detached) {
    all_remove(t);
    vm_state_free(&t->snap);
    free(t);
  }
}

/* ---- the quantum runner ------------------------------------------------- */

static void run_task_quantum(VM *vm, Task *t) {
  /* detach the current (main or caller) state; it stays a GC root through
   * g.parked_main while the task runs */
  VmSnapshot main;
  vm_state_take(vm, &main);
  g.parked_main = &main;

  vm_state_put(vm, &t->snap);

  /* deliver a pending resume (completion of the parked native call) */
  if (vm->suspended) {
    if (t->yield_now) {
      vm_state_resume(vm, val_nil());
      t->yield_now = 0;
    } else if (t->resume_is_error) {
      vm_state_resume(vm, val_nil());
      vm_raise(vm, t->resume_error);
    } else {
      vm_state_resume(vm, t->resume_value);
    }
    t->resume_value = val_nil();
    t->resume_is_error = 0;
    t->resume_error = val_nil();
  }

  g.current_id = t->id;
  /* A task error is captured on the Task and re-raised when the task is
   * awaited; it is not an uncaught program error, so the VM must not print
   * its trace from inside the task slice. */
  int saved_no_trace = vm->no_trace;
  vm->no_trace = 1;
  int r = vm_run_suspended(vm);
  vm->no_trace = saved_no_trace;
  int was_suspended = vm->suspended;
  int has_err = vm->has_error;
  Value err = vm->error_val;
  Value result = val_nil();
  if (r == 0 && !was_suspended && vm->top > 0) result = vm->stack[vm->top - 1];

  if (was_suspended) {
    t->suspended = 1;
    if (t->yield_now) { /* Async.yield: back of the ready queue */
      t->yield_now = 0;
      t->state = TASK_READY;
      t->resume_value = val_nil();
      t->resume_is_error = 0;
      ready_push(t);
    }
    /* otherwise the yielding native parked it on a wait list/timer */
  } else {
    t->suspended = 0;
  }

  vm_state_take(vm, &t->snap);
  g.current_id = 0;
  vm_state_put(vm, &main);
  g.parked_main = NULL;
  g.run_count++;

  if (!was_suspended) {
    if (r == 0) task_complete(vm, t, result, val_nil(), 0);
    else if (t->state != TASK_WAITING || 1) {
      if (t->state == TASK_READY || t->state == TASK_SLEEPING) {
        /* error came from the resume error injection before running */
      }
      task_complete(vm, t, val_nil(), has_err ? err : vm->error_val, 1);
    }
  }
}

/* ---- scheduler core ------------------------------------------------------ */

static void timers_fire(double now) {
  for (;;) {
    Task *t = timer_due(now);
    if (!t) break;
    task_wake(t, val_nil(), 0);
  }
  /* one-shot timer callbacks (Async.after) */
  TimerCb **l = &g.timers_cb;
  while (*l) {
    TimerCb *tc = *l;
    if (tc->wake_at <= now) {
      *l = tc->next;
      Task *t = task_spawn(g.vm, tc->closure, NULL, 0);
      if (t->state == TASK_READY) ready_push(t);
      free(tc);
    } else l = &tc->next;
  }
}

static double timer_next_deadline(void) {
  double best = 0;
  for (Task *t = g.timers; t; t = t->qnext)
    if (best == 0 || t->wake_at < best) best = t->wake_at;
  for (TimerCb *tc = g.timers_cb; tc; tc = tc->next)
    if (best == 0 || tc->wake_at < best) best = tc->wake_at;
  return best;
}

static int sched_has_runnable(void) {
  if (g.ready_head) return 1;
  if (timer_next_deadline() != 0) return 1;
  return 0;
}

/* Advance the scheduler by one step. Returns 1 if something ran. If no
 * task is ready but a timer is pending, sleeps until the next deadline. */
static int sched_step(VM *vm) {
  timers_fire(por_monotonic());
  Task *t = ready_pop();
  if (!t) {
    double next = timer_next_deadline();
    if (next != 0) {
      double wait = next - por_monotonic();
      if (wait > 0) por_sleep_ms((int64_t)(wait * 1000.0) + 1);
      timers_fire(por_monotonic());
      t = ready_pop();
      if (!t) t = ready_pop();
    }
  }
  if (!t) return 0;
  run_task_quantum(vm, t);
  return 1;
}

/* Run the scheduler from the main (non-task) state until no work remains.
 * Returns the number of task quanta executed. */
static int sched_drain(VM *vm) {
  int n = 0;
  for (;;) {
    if (vm->exit_requested || por_interrupted()) break;
    if (!sched_has_runnable()) break;
    if (!sched_step(vm)) break;
    n++;
  }
  return n;
}

/* Main-state blocking wait for a predicate; pumps the scheduler. */
static void sched_block_main(VM *vm, Task *target) {
  while (!(target->state == TASK_DONE || target->state == TASK_FAILED)) {
    if (vm->exit_requested || por_interrupted()) break;
    if (!sched_has_runnable()) break; /* deadlock: target can never finish */
    if (!sched_step(vm)) break;
  }
}

/* ---- POORIA-facing natives ----------------------------------------------- */

static Value n_async_spawn(VM *vm, Value *args, int argc) {
  if (argc < 1 || (!is_obj(args[0], OBJ_CLOSURE) && !is_obj(args[0], OBJ_NATIVE))) {
    por_throw_msg(vm, "fault", "Async.spawn: argument 1 must be a function");
    return val_nil();
  }
  Task *t = task_spawn(vm, args[0], argc > 1 ? &args[1] : NULL, argc - 1);
  if (t->state == TASK_READY && !t->suspended) ready_push(t);
  else if (t->state == TASK_READY && t->suspended) ready_push(t);
  return val_int(t->id);
}

/* shared by sleep (task: park; main: block) */
static Value n_async_sleep(VM *vm, Value *args, int argc) {
  Value ms = POR_ARG_INT(vm, args, argc, 0, "Async.sleep");
  if (vm->has_error) return val_nil();
  if (ms.i < 0) { por_throw_msg(vm, "fault", "Async.sleep: ms must be >= 0"); return val_nil(); }
  Task *cur = current_task();
  if (!cur) { if (ms.i > 0) por_sleep_ms(ms.i); return val_nil(); }
  cur->wake_at = por_monotonic() + (double)ms.i / 1000.0;
  cur->state = TASK_SLEEPING;
  timer_add(cur);
  por_suspend(vm);
  return val_nil();
}

static Value n_async_yield(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
  Task *cur = current_task();
  if (!cur) return val_nil(); /* main: nothing to yield to */
  cur->yield_now = 1;
  por_suspend(vm);
  return val_nil();
}

/* Await: return the task's result; re-raise its error. In a task this
 * parks on the join list; in main it pumps the scheduler. */
static Value n_async_await(VM *vm, Value *args, int argc) {
  Value idv = POR_ARG_INT(vm, args, argc, 0, "Async.await");
  if (vm->has_error) return val_nil();
  Task *t = task_find((int)idv.i);
  if (!t) { por_throw_msg(vm, "fault", "Async.await: unknown task %lld", (long long)idv.i); return val_nil(); }
  Task *cur = current_task();
  if (cur == t) { por_throw_msg(vm, "fault", "Async.await: a task cannot await itself"); return val_nil(); }
  if (t->state == TASK_DONE) return t->result;
  if (t->state == TASK_FAILED) { vm_raise(vm, t->error); return val_nil(); }
  /* ensure a failed task's error is an Error object even if it wasn't */
  if (cur) {
    cur->state = TASK_WAITING;
    cur->wait_kind = WAIT_JOIN;
    cur->join_target = t;
    por_suspend(vm);
    return val_nil();
  }
  sched_block_main(vm, t);
  if (t->state == TASK_FAILED) { vm_raise(vm, t->error); return val_nil(); }
  if (t->state == TASK_DONE) return t->result;
  por_throw_msg(vm, "fault", "Async.await: task %d never completed (deadlock)", t->id);
  return val_nil();
}

static Value status_map(VM *vm, Task *t) {
  Map *m = map_new(vm, 8);
  vm_push(vm, val_obj((Obj *)m));
#define SETS(key, val) do { \
    Str *ks_ = str_new(vm, (key), (int)strlen(key)); vm_push(vm, val_obj((Obj *)ks_)); \
    Value vv_ = (val); map_set(vm, m, vm_pop(vm), vv_); } while (0)
  SETS("id", val_int(t->id));
  const char *st = t->state == TASK_READY ? "ready" : t->state == TASK_SLEEPING ? "sleeping"
                 : t->state == TASK_WAITING ? "waiting" : t->state == TASK_DONE ? "done" : "failed";
  SETS("state", val_obj((Obj *)str_new(vm, st, (int)strlen(st))));
  SETS("done", val_bool(t->state == TASK_DONE || t->state == TASK_FAILED));
  SETS("ok", val_bool(t->state == TASK_DONE));
  if (t->state == TASK_DONE) SETS("value", t->result);
  if (t->state == TASK_FAILED) {
    char *msg = vm_value_string(vm, t->error);
    SETS("error", val_obj((Obj *)str_new(vm, msg, (int)strlen(msg))));
    free(msg);
  }
  vm_pop(vm);
  return val_obj((Obj *)m);
#undef SETS
}

static Value n_async_status(VM *vm, Value *args, int argc) {
  Value idv = POR_ARG_INT(vm, args, argc, 0, "Async.status");
  if (vm->has_error) return val_nil();
  Task *t = task_find((int)idv.i);
  if (!t) { por_throw_msg(vm, "fault", "Async.status: unknown task %lld", (long long)idv.i); return val_nil(); }
  return status_map(vm, t);
}

static Value n_async_done(VM *vm, Value *args, int argc) {
  Value idv = POR_ARG_INT(vm, args, argc, 0, "Async.done");
  if (vm->has_error) return val_nil();
  Task *t = task_find((int)idv.i);
  return val_bool(t && (t->state == TASK_DONE || t->state == TASK_FAILED));
}

static Value n_async_cancel(VM *vm, Value *args, int argc) {
  Value idv = POR_ARG_INT(vm, args, argc, 0, "Async.cancel");
  if (vm->has_error) return val_nil();
  Task *t = task_find((int)idv.i);
  if (!t) { por_throw_msg(vm, "fault", "Async.cancel: unknown task %lld", (long long)idv.i); return val_nil(); }
  if (t->state == TASK_DONE || t->state == TASK_FAILED) return val_bool(0);
  t->cancel_requested = 1;
  if (t->state == TASK_SLEEPING || t->state == TASK_WAITING) {
    /* remove from whatever list it is parked on */
    if (t->state == TASK_SLEEPING) {
      Task **l = &g.timers;
      while (*l && *l != t) l = &(*l)->qnext;
      if (*l) *l = t->qnext;
      t->qnext = NULL;
    } else {
      Channel *c = t->wait_channel;
      if (c) {
        Waiter **head = t->wait_kind == WAIT_CHANNEL ? &c->recv_waiters : &c->send_waiters;
        Waiter **wl = head;
        while (*wl && (*wl)->task != t) wl = &(*wl)->next;
        if (*wl) { Waiter *w = *wl; *wl = w->next; free(w); }
      }
      /* join waiters resolve themselves when the target completes */
      t->wait_kind = WAIT_NONE;
    }
    task_wake_error_text(t, "task cancelled", "cancelled");
    return val_bool(1);
  }
  return val_bool(1); /* READY: fails at its next resume point */
}

static Value n_async_cancelled(VM *vm, Value *args, int argc) {
  (void)vm; (void)args; (void)argc;
  Task *cur = current_task();
  return val_bool(cur ? cur->cancel_requested : 0);
}

static Value n_async_detach(VM *vm, Value *args, int argc) {
  Value idv = POR_ARG_INT(vm, args, argc, 0, "Async.detach");
  if (vm->has_error) return val_nil();
  Task *t = task_find((int)idv.i);
  if (!t) { por_throw_msg(vm, "fault", "Async.detach: unknown task %lld", (long long)idv.i); return val_nil(); }
  t->detached = 1;
  if (t->state == TASK_DONE || t->state == TASK_FAILED) {
    all_remove(t);
    vm_state_free(&t->snap);
    free(t);
  }
  return val_nil();
}

static Value n_async_release(VM *vm, Value *args, int argc) {
  /* alias for detach, kept for symmetry in user code */
  return n_async_detach(vm, args, argc);
}

static Value n_async_run(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
  if (current_task()) {
    /* inside a task: a background task calling run_until_idle would
     * deadlock the loop; treat it as a yield so ready tasks progress */
    return n_async_yield(vm, args, argc);
  }
  int n = sched_drain(vm);
  return val_int(n);
}

static Value n_async_step(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
  if (current_task()) { n_async_yield(vm, args, argc); return val_int(1); }
  return val_int(sched_step(vm) ? 1 : 0);
}

static Value n_async_after(VM *vm, Value *args, int argc) {
  Value ms = POR_ARG_INT(vm, args, argc, 0, "Async.after");
  if (vm->has_error) return val_nil();
  if (ms.i < 0) { por_throw_msg(vm, "fault", "Async.after: ms must be >= 0"); return val_nil(); }
  if (argc < 2 || (!is_obj(args[1], OBJ_CLOSURE) && !is_obj(args[1], OBJ_NATIVE))) {
    por_throw_msg(vm, "fault", "Async.after: argument 2 must be a function");
    return val_nil();
  }
  TimerCb *tc = por_calloc(1, sizeof *tc);
  tc->wake_at = por_monotonic() + (double)ms.i / 1000.0;
  tc->closure = args[1];
  tc->next = g.timers_cb;
  g.timers_cb = tc;
  return val_int(++g.next_timer_id);
}

/* ---- channels natives ----------------------------------------------------- */

static Channel *arg_channel(VM *vm, Value *args, int argc, const char *fn) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, fn);
  if (vm->has_error) return NULL;
  Channel *c = por_handle_get(SLOT_CHANNEL, (void *)(uintptr_t)hv.i);
  if (!c) { por_throw_msg(vm, "fault", "%s: invalid or closed channel handle", fn); return NULL; }
  return c;
}

static Value n_async_channel(VM *vm, Value *args, int argc) {
  int64_t cap = 16;
  if (argc > 0) {
    if (args[0].tag != VAL_INT) { por_throw_msg(vm, "fault", "Async.channel: capacity must be Int"); return val_nil(); }
    cap = args[0].i;
    if (cap < 0) { por_throw_msg(vm, "fault", "Async.channel: capacity must be >= 0"); return val_nil(); }
    if (cap > 1000000) cap = 1000000;
  }
  Channel *c = channel_new();
  int cap0 = (int)cap;
  if (cap0 > 0) {
    free(c->items);
    c->cap = cap0;
    c->items = por_calloc((size_t)c->cap, sizeof(Value));
  }
  void *h = por_handle_new(SLOT_CHANNEL, c);
  if (!h) { channel_destroy(c); por_throw_msg(vm, "fault", "Async.channel: too many channels"); return val_nil(); }
  return val_int((int64_t)(uintptr_t)h);
}

static Value n_async_send(VM *vm, Value *args, int argc) {
  if (argc < 2) { por_throw_msg(vm, "fault", "Async.send: expected 2 arguments"); return val_nil(); }
  Channel *c = arg_channel(vm, args, argc, "Async.send");
  if (!c) return val_nil();
  Value v = args[1];
  if (c->closed) { por_throw_msg(vm, "fault", "Async.send: channel is closed"); return val_nil(); }
  /* a parked receiver takes it directly */
  Task *r = waiter_pop(&c->recv_waiters);
  if (r) { task_wake(r, v, 0); return val_nil(); }
  /* buffered channel with room (cap was set as buffer size) */
  if (c->len < c->cap) { channel_push(c, v); return val_nil(); }
  /* otherwise park the sender on the send list; recv pulls from it */
  Task *cur = current_task();
  if (!cur) { /* main: can't park, but buffer is full: grow it (documented) */
    channel_push(c, v);
    return val_nil();
  }
  cur->state = TASK_WAITING;
  cur->wait_kind = WAIT_CHANNEL;
  cur->wait_channel = c;
  cur->resume_value = v; /* the value being sent; recv picks it up */
  waiter_add(&c->send_waiters, cur);
  por_suspend(vm);
  return val_nil();
}

static Value n_async_recv(VM *vm, Value *args, int argc) {
  Channel *c = arg_channel(vm, args, argc, "Async.recv");
  if (!c) return val_nil();
  Value out;
  if (channel_pop(c, &out)) return out;
  /* a parked sender hands its value over */
  Task *s = waiter_pop(&c->send_waiters);
  if (s) {
    Value v = s->resume_value;
    s->resume_value = val_nil();
    task_wake(s, val_nil(), 0); /* sender's send() returns nil */
    return v;
  }
  if (c->closed) { por_throw_msg(vm, "fault", "Async.recv: channel is closed"); return val_nil(); }
  Task *cur = current_task();
  if (!cur) {
    por_throw_msg(vm, "fault", "Async.recv: channel is empty and no task is waiting (blocking recv outside a task)");
    return val_nil();
  }
  cur->state = TASK_WAITING;
  cur->wait_kind = WAIT_CHANNEL;
  cur->wait_channel = c;
  waiter_add(&c->recv_waiters, cur);
  por_suspend(vm);
  return val_nil();
}

static Value n_async_try_recv(VM *vm, Value *args, int argc) {
  Channel *c = arg_channel(vm, args, argc, "Async.try_recv");
  if (!c) return val_nil();
  Value out;
  if (channel_pop(c, &out)) return out;
  Task *s = waiter_pop(&c->send_waiters);
  if (s) {
    Value v = s->resume_value;
    s->resume_value = val_nil();
    task_wake(s, val_nil(), 0);
    return v;
  }
  return val_nil();
}

static Value n_async_close(VM *vm, Value *args, int argc) {
  Channel *c = arg_channel(vm, args, argc, "Async.close");
  if (!c) return val_nil();
  c->closed = 1;
  /* wake everyone parked: receivers get an error, senders get an error */
  Task *t;
  while ((t = waiter_pop(&c->recv_waiters))) task_wake_error_text(t, "channel closed", "closed");
  while ((t = waiter_pop(&c->send_waiters))) {
    t->resume_value = val_nil();
    task_wake_error_text(t, "channel closed", "closed");
  }
  return val_nil();
}

static Value n_async_channel_closed(VM *vm, Value *args, int argc) {
  Channel *c = arg_channel(vm, args, argc, "Async.channel_closed");
  if (!c) return val_nil();
  return val_bool(c->closed);
}

static Value n_async_channel_size(VM *vm, Value *args, int argc) {
  Channel *c = arg_channel(vm, args, argc, "Async.channel_size");
  if (!c) return val_nil();
  return val_int(c->len);
}

static Value n_async_stats(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
  Map *m = map_new(vm, 8);
  vm_push(vm, val_obj((Obj *)m));
  int n_ready = 0, n_sleep = 0, n_wait = 0, n_done = 0, n_fail = 0;
  for (Task *t = g.all; t; t = t->all_next) {
    switch (t->state) {
      case TASK_READY: n_ready++; break;
      case TASK_SLEEPING: n_sleep++; break;
      case TASK_WAITING: n_wait++; break;
      case TASK_DONE: n_done++; break;
      case TASK_FAILED: n_fail++; break;
    }
  }
  Str *ks; Value kk;
  ks = str_new(vm, "tasks", 5); vm_push(vm, val_obj((Obj *)ks)); kk = vm_pop(vm);
  map_set(vm, m, kk, val_int(n_ready + n_sleep + n_wait));
  ks = str_new(vm, "ready", 5); vm_push(vm, val_obj((Obj *)ks)); kk = vm_pop(vm);
  map_set(vm, m, kk, val_int(n_ready));
  ks = str_new(vm, "sleeping", 8); vm_push(vm, val_obj((Obj *)ks)); kk = vm_pop(vm);
  map_set(vm, m, kk, val_int(n_sleep));
  ks = str_new(vm, "waiting", 7); vm_push(vm, val_obj((Obj *)ks)); kk = vm_pop(vm);
  map_set(vm, m, kk, val_int(n_wait));
  ks = str_new(vm, "completed", 9); vm_push(vm, val_obj((Obj *)ks)); kk = vm_pop(vm);
  map_set(vm, m, kk, val_int(n_done));
  ks = str_new(vm, "failed", 6); vm_push(vm, val_obj((Obj *)ks)); kk = vm_pop(vm);
  map_set(vm, m, kk, val_int(n_fail));
  ks = str_new(vm, "quanta", 6); vm_push(vm, val_obj((Obj *)ks)); kk = vm_pop(vm);
  map_set(vm, m, kk, val_int(g.run_count));
  vm_pop(vm);
  return val_obj((Obj *)m);
}

/* Deadlock detection helper: 1 when tasks exist but none can run. */
static Value n_async_deadlocked(VM *vm, Value *args, int argc) {
  (void)vm; (void)args; (void)argc;
  int live = 0;
  for (Task *t = g.all; t; t = t->all_next)
    if (t->state != TASK_DONE && t->state != TASK_FAILED) live++;
  if (!live) return val_bool(0);
  return val_bool(!sched_has_runnable());
}

/* ---- lifecycle ----------------------------------------------------------- */

static void async_shutdown(VM *vm) {
  (void)vm;
  for (Task *t = g.all; t; t = t->all_next) vm_state_free(&t->snap);
  while (g.all) {
    Task *n = g.all->all_next;
    free(g.all);
    g.all = n;
  }
  while (g.timers_cb) { TimerCb *n = g.timers_cb->next; free(g.timers_cb); g.timers_cb = n; }
  while (g.channels) channel_destroy(g.channels);
  g.ready_head = g.ready_tail = g.timers = g.all = NULL;
  g.timers_cb = NULL;
  g.channels = NULL;
  g.parked_main = NULL;
  g.inited = 0;
}

/* Called lazily when the first Async native runs: registers GC roots and
 * the shutdown hook on the VM in use. */
static void async_ensure_init(VM *vm) {
  if (g.inited && g.vm == vm) return;
  memset(&g, 0, sizeof g);
  g.vm = vm;
  g.inited = 1;
  g.root_id = por_roots_add(vm, sched_mark, NULL);
  por_on_shutdown(vm, async_shutdown);
}

#define ASYNC_INIT(vm) async_ensure_init(vm)

static Value n_async_spawn_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_spawn(vm, args, argc); }
static Value n_async_sleep_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_sleep(vm, args, argc); }
static Value n_async_yield_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_yield(vm, args, argc); }
static Value n_async_await_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_await(vm, args, argc); }
static Value n_async_status_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_status(vm, args, argc); }
static Value n_async_done_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_done(vm, args, argc); }
static Value n_async_cancel_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_cancel(vm, args, argc); }
static Value n_async_cancelled_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_cancelled(vm, args, argc); }
static Value n_async_detach_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_detach(vm, args, argc); }
static Value n_async_release_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_release(vm, args, argc); }
static Value n_async_run_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_run(vm, args, argc); }
static Value n_async_step_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_step(vm, args, argc); }
static Value n_async_after_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_after(vm, args, argc); }
static Value n_async_channel_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_channel(vm, args, argc); }
static Value n_async_send_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_send(vm, args, argc); }
static Value n_async_recv_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_recv(vm, args, argc); }
static Value n_async_try_recv_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_try_recv(vm, args, argc); }
static Value n_async_close_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_close(vm, args, argc); }
static Value n_async_channel_closed_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_channel_closed(vm, args, argc); }
static Value n_async_channel_size_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_channel_size(vm, args, argc); }
static Value n_async_stats_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_stats(vm, args, argc); }
static Value n_async_deadlocked_wrap(VM *vm, Value *args, int argc) { ASYNC_INIT(vm); return n_async_deadlocked(vm, args, argc); }

int por_ext_async_register(int abi) {
  if (abi != POR_EXT_ABI) return -1;
  int rc = 0;
  rc |= por_register("async_spawn", n_async_spawn_wrap, -1);
  rc |= por_register("async_sleep", n_async_sleep_wrap, 1);
  rc |= por_register("async_yield", n_async_yield_wrap, 0);
  rc |= por_register("async_await", n_async_await_wrap, 1);
  rc |= por_register("async_status", n_async_status_wrap, 1);
  rc |= por_register("async_done", n_async_done_wrap, 1);
  rc |= por_register("async_cancel", n_async_cancel_wrap, 1);
  rc |= por_register("async_cancelled", n_async_cancelled_wrap, 0);
  rc |= por_register("async_detach", n_async_detach_wrap, 1);
  rc |= por_register("async_release", n_async_release_wrap, 1);
  rc |= por_register("async_run", n_async_run_wrap, 0);
  rc |= por_register("async_step", n_async_step_wrap, 0);
  rc |= por_register("async_after", n_async_after_wrap, 2);
  rc |= por_register("async_channel", n_async_channel_wrap, -1);
  rc |= por_register("async_send", n_async_send_wrap, 2);
  rc |= por_register("async_recv", n_async_recv_wrap, 1);
  rc |= por_register("async_try_recv", n_async_try_recv_wrap, 1);
  rc |= por_register("async_close", n_async_close_wrap, 1);
  rc |= por_register("async_channel_closed", n_async_channel_closed_wrap, 1);
  rc |= por_register("async_channel_size", n_async_channel_size_wrap, 1);
  rc |= por_register("async_stats", n_async_stats_wrap, 0);
  rc |= por_register("async_deadlocked", n_async_deadlocked_wrap, 0);
  return rc == 0 ? 0 : -1;
}
