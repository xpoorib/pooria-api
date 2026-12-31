# Async module: cooperative tasks, channels, timers and structured helpers.
#
# The scheduler is ext/async_ext.c: one VM, one OS thread, deterministic
# cooperative scheduling. A task runs until it reaches a suspension point
# (sleep, yield, channel send/recv that would block, await). "spawn" starts
# a task immediately (it runs its first quantum synchronously when the
# scheduler next yields); "await" parks the caller until the task finishes
# and returns its result (or re-raises its error). Tasks are identified by
# Int ids.
#
# This is real concurrency at the task level, NOT parallel threads: CPU
# bound work does not speed up, and a task that never yields blocks
# everyone. I/O is still blocking. The scheduler is a genuine event loop
# for timers/channels (see docs/ASYNC.md).
#
# Error kind "fault" for bad arguments; "cancelled" when a cancelled task
# is awaited.

use Collections.

native async_spawn(f as Func) as Int.
native async_sleep(ms as Int) as Void.
native async_yield() as Void.
native async_await(id as Int) as Any.
native async_status(id as Int) as Text.
native async_done(id as Int) as Bool.
native async_cancel(id as Int) as Void.
native async_cancelled() as Bool.
native async_detach(id as Int) as Void.
native async_release(id as Int) as Void.
native async_run() as Int.
native async_step() as Int.
native async_after(ms as Int, f as Func) as Int.
native async_channel(cap as Int) as Int.
native async_send(ch as Int, v as Any) as Void.
native async_recv(ch as Int) as Any.
native async_try_recv(ch as Int) as Any.
native async_close(ch as Int) as Void.
native async_channel_closed(ch as Int) as Bool.
native async_channel_size(ch as Int) as Int.
native async_stats() as Map[Any, Any].
native async_deadlocked() as Bool.

type AsyncStats {
  tasks as Int,
  ready as Int,
  sleeping as Int,
  waiting as Int,
  completed as Int,
  failed as Int,
  quanta as Int
}

type TaskOutcome {
  ok as Bool,
  value as Any,
  error as Text
}

# ---- tasks -----------------------------------------------------------------

# Start a no-argument function as a task; returns its task id.
function spawn(f as Func) as Int
  return async_spawn(f).
end

# Start a function that takes one List argument as a task.
function spawn_args(f as Func, args as List[Any]) as Int
  let thunk be function() as Any
    return f(args).
  end.
  return async_spawn(thunk).
end

# Wait for a task and return its result. Re-raises the task's error.
function await(id as Int) as Any
  return async_await(id).
end

# Wait for a task, capturing failure instead of raising.
function await_safe(id as Int) as TaskOutcome
  attempt
    let v be async_await(id).
    return TaskOutcome { ok: true, value: v, error: "" }.
  rescue e as Error
    return TaskOutcome { ok: false, value: nil, error: e.message }.
  end
end

# "ready", "sleeping", "waiting", "done" or "failed".
function status(id as Int) as Text
  return async_status(id).
end

function done(id as Int) as Bool
  return async_done(id).
end

# Request cancellation; the task fails with a "cancelled" error at its
# next suspension point. A task that never yields cannot be interrupted.
function cancel(id as Int) as Void
  async_cancel(id).
end

# True when the *current* task has been cancelled.
function cancelled() as Bool
  return async_cancelled().
end

# Forget a task's result once it finished (frees its record).
function detach(id as Int) as Void
  async_detach(id).
end

function release(id as Int) as Void
  async_release(id).
end

# Run the scheduler until every task finishes (including timer callbacks
# and anything they spawn). Returns the number of scheduler quanta run
# (a task slice executed). Calling run from inside a task yields instead.
function run() as Int
  return async_run().
end

# Run one scheduler step; returns 1 if a task ran (or, inside a task,
# after yielding once) and 0 when nothing is ready.
function step() as Int
  return async_step().
end

# Cooperative sleep for `ms` milliseconds (yields to other tasks).
function sleep(ms as Int) as Void
  async_sleep(ms).
end

# Let other ready tasks run, then continue.
function yield_now() as Void
  async_yield().
end

# Schedule `f` to be called after `ms` milliseconds of scheduler time.
function after(ms as Int, f as Func) as Int
  return async_after(ms, f).
end

# Run `f` as a task and await it immediately.
function run_to_completion(f as Func) as Any
  let id be async_spawn(f).
  return async_await(id).
end

# Run several no-argument functions as tasks concurrently and return their
# results in order (List[Any]). If any fails, the error propagates after
# all tasks have settled.
function all(funcs as List[Any]) as List[Any]
  let ids be [].
  for f in funcs do
    let fn as Func be f.
    Collections.push(ids, async_spawn(fn)).
  end
  let out be [].
  for id in ids do
    let tid as Int be id.
    Collections.push(out, async_await(tid)).
  end
  return out.
end

# Wait for the first task in `ids` to finish and return its id.
# Uses async_step so the wait works both from the main state (pumps the
# scheduler) and from inside a task (yields to other tasks). Returns -1
# if the list is empty or nothing remains runnable (all tasks deadlocked).
function first_done(ids as List[Any]) as Int
  if len(ids) == 0 then
    return -1.
  end
  let waiting be true.
  let spins be 0.
  while waiting do
    let i be 0.
    while i < len(ids) do
      let tid be to_int(to_text(ids[i])).
      if async_done(tid) then
        return tid.
      end
      set i to i + 1.
    end
    async_step().
    if async_deadlocked() then
      return -1.
    end
    set spins to spins + 1.
    if spins > 100000000 then
      return -1.
    end
  end
  return -1.
end

# ---- channels --------------------------------------------------------------

# Create a channel with buffer capacity `cap` (0 = rendezvous).
function channel(cap as Int) as Int
  return async_channel(cap).
end

function send(ch as Int, v as Any) as Void
  async_send(ch, v).
end

function recv(ch as Int) as Any
  return async_recv(ch).
end

# Non-blocking receive: returns nil when nothing is available.
function try_recv(ch as Int) as Any
  return async_try_recv(ch).
end

function close(ch as Int) as Void
  async_close(ch).
end

function channel_closed(ch as Int) as Bool
  return async_channel_closed(ch).
end

function channel_size(ch as Int) as Int
  return async_channel_size(ch).
end

# ---- scheduler state -------------------------------------------------------

function stats() as AsyncStats
  let s be async_stats().
  return AsyncStats {
    tasks: to_int(to_text(s["tasks"])),
    ready: to_int(to_text(s["ready"])),
    sleeping: to_int(to_text(s["sleeping"])),
    waiting: to_int(to_text(s["waiting"])),
    completed: to_int(to_text(s["completed"])),
    failed: to_int(to_text(s["failed"])),
    quanta: to_int(to_text(s["quanta"]))
  }.
end

# True when every live task is blocked with no timer or channel event that
# could wake it (a deadlock).
function deadlocked() as Bool
  return async_deadlocked().
end
