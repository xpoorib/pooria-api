# System module: environment variables, command-line arguments, host
# information and child processes.
#
# Child processes are spawned directly (fork + execvp, no shell), so
# arguments are passed verbatim and shell metacharacters are never
# interpreted. `exec` captures stdout/stderr with a timeout (default
# 30 s); `spawn` returns immediately with a PID for background work and
# `wait` polls it.
#
# Error kind "system" for OS failures, "fault" for bad arguments.

native sys_args() as List[Any].
native sys_argv0() as Text.
native sys_env(name as Text) as Any.
native sys_env_or(name as Text, default as Text) as Text.
native sys_set_env(name as Text, value as Text) as Void.
native sys_unset_env(name as Text) as Void.
native sys_env_all() as Map[Any, Any].
native sys_platform() as Text.
native sys_arch() as Text.
native sys_pid() as Int.
native sys_cwd() as Text.
native sys_chdir(path as Text) as Void.
native sys_hostname() as Text.
native sys_cpu_count() as Int.
native sys_exec(argv as List[Any], opts as Map[Any, Any]) as Map[Any, Any].
native sys_spawn(argv as List[Any]) as Int.
native sys_wait(pid as Int, timeout_ms as Int) as Map[Any, Any].

type ExecResult {
  ok as Bool,
  code as Int,
  stdout as Text,
  stderr as Text
}

type WaitResult {
  done as Bool,
  code as Int
}

# ---- arguments --------------------------------------------------------------

# Arguments passed after the script path (`por run app.por a b` -> ["a", "b"]).
function args() as List[Any]
  return sys_args().
end

# The script path as invoked.
function program_name() as Text
  return sys_argv0().
end

# ---- environment ------------------------------------------------------------

# Value of an environment variable, or nil when unset.
function env(name as Text) as Any
  return sys_env(name).
end

# Value of an environment variable, or `default` when unset.
function env_or(name as Text, default as Text) as Text
  return sys_env_or(name, default).
end

function has_env(name as Text) as Bool
  let v be sys_env(name).
  if type_of(v) == "Nil" then
    return false.
  end
  return true.
end

function set_env(name as Text, value as Text) as Void
  sys_set_env(name, value).
end

function unset_env(name as Text) as Void
  sys_unset_env(name).
end

# The whole environment as Map[Text, Text].
function env_all() as Map[Any, Any]
  return sys_env_all().
end

# ---- host information -------------------------------------------------------

# "linux", "macos", "windows", "bsd" or "posix".
function platform() as Text
  return sys_platform().
end

# "x86_64", "arm64", "x86", "arm", "riscv" or "unknown".
function arch() as Text
  return sys_arch().
end

function pid() as Int
  return sys_pid().
end

function cwd() as Text
  return sys_cwd().
end

function chdir(path as Text) as Void
  sys_chdir(path).
end

function hostname() as Text
  return sys_hostname().
end

function cpu_count() as Int
  return sys_cpu_count().
end

# ---- child processes --------------------------------------------------------

# Run a program to completion and capture its output.
#   argv: List[Text], element 0 is the executable (searched on PATH)
#   opts: Map, optional keys:
#     stdin: Text       bytes written to the child's stdin
#     timeout_ms: Int   kill the child after this many ms (default 30000)
# Returns ExecResult { ok, code, stdout, stderr }. ok is true when code == 0.
# Raises "system" when the process cannot be started or times out.
function exec(argv as List[Any]) as ExecResult
  let r be sys_exec(argv, {}).
  return ExecResult {
    ok: to_text(r["ok"]) == "true",
    code: to_int(to_text(r["code"])),
    stdout: to_text(r["stdout"]),
    stderr: to_text(r["stderr"])
  }.
end

function exec_opts(argv as List[Any], opts as Map[Any, Any]) as ExecResult
  let r be sys_exec(argv, opts).
  return ExecResult {
    ok: to_text(r["ok"]) == "true",
    code: to_int(to_text(r["code"])),
    stdout: to_text(r["stdout"]),
    stderr: to_text(r["stderr"])
  }.
end

# Convenience: run with no arguments and return stdout ("" on failure).
function run(exe as Text) as Text
  let r be sys_exec([exe], {}).
  return to_text(r["stdout"]).
end

# Start a background process; returns its PID. Output is inherited.
function spawn(argv as List[Any]) as Int
  return sys_spawn(argv).
end

# Poll a background process. timeout_ms = 0 checks without waiting.
function wait(pid as Int) as WaitResult
  let r be sys_wait(pid, 0).
  return WaitResult { done: to_text(r["done"]) == "true", code: to_int(to_text(r["code"])) }.
end

function wait_for(pid as Int, timeout_ms as Int) as WaitResult
  let r be sys_wait(pid, timeout_ms).
  return WaitResult { done: to_text(r["done"]) == "true", code: to_int(to_text(r["code"])) }.
end

# Run a shell command line (POSIX: /bin/sh -c; Windows: cmd /c). This is
# the ONLY API that interprets shell syntax; prefer `exec` for anything
# that takes user input.
function shell(command as Text) as ExecResult
  if sys_platform() == "windows" then
    return exec(["cmd", "/c", command]).
  end
  return exec(["/bin/sh", "-c", command]).
end
