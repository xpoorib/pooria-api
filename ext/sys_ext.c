#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* expose strcasecmp/strcasestr/_SC_* under -std=c11 */
#endif
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
/* POORIA System native extension — environment variables, program
 * arguments, host information, and child processes.
 *
 * Processes are spawned with fork+execvp (argv array, NO shell unless the
 * caller explicitly asks for `sys_run_shell`), with stdout/stderr captured
 * through pipes and a hard timeout that kills the child. This is the only
 * place in the runtime that creates processes; a POORIA script cannot run
 * a command string implicitly (System.exec takes single arguments as a
 * List[Text], so shell metacharacters are never interpreted).
 *
 * Arguments: `sys_args()` returns the arguments after the script path
 * given on the `por run script.pooria arg1 arg2` command line (the CLI
 * stores them via por_set_args). `sys_argv0()` is the script path.
 *
 * Error kinds: "system" for OS failures, "fault" for bad arguments.
 */
#include "pooria.h"
#include "../src/common.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <process.h>
#define sys_getpid _getpid
#define sys_getcwd _getcwd
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <poll.h>
extern char **environ;
#define sys_getpid getpid
#define sys_getcwd getcwd
#endif

/* ---- process arguments ---------------------------------------------------- */

static char **g_args = NULL;
static int g_nargs = 0;
static char *g_argv0 = NULL;

/* Called by the CLI with the arguments following the script path. */
void por_set_args(int argc, char **argv) {
  for (int i = 0; i < g_nargs; i++) free(g_args[i]);
  free(g_args);
  g_args = NULL;
  g_nargs = 0;
  free(g_argv0);
  g_argv0 = NULL;
  if (argc <= 0) return;
  g_argv0 = por_strdup(argv[0]);
  g_nargs = argc - 1;
  if (g_nargs > 0) {
    g_args = por_calloc((size_t)g_nargs, sizeof(char *));
    for (int i = 0; i < g_nargs; i++) g_args[i] = por_strdup(argv[i + 1]);
  }
}

static Value n_sys_args(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
  List *l = list_new(vm, g_nargs > 0 ? g_nargs : 1);
  vm_push(vm, val_obj((Obj *)l));
  for (int i = 0; i < g_nargs; i++) {
    Value sv = val_obj((Obj *)str_new(vm, g_args[i], (int)strlen(g_args[i])));
    vm_push(vm, sv);
    list_push_value(vm, l, vm_pop(vm));
  }
  vm_pop(vm);
  return val_obj((Obj *)l);
}

static Value n_sys_argv0(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
  const char *s = g_argv0 ? g_argv0 : "";
  return val_obj((Obj *)str_new(vm, s, (int)strlen(s)));
}

/* ---- environment ---------------------------------------------------------- */

static Value n_sys_env(VM *vm, Value *args, int argc) {
  Value nv = POR_ARG_TEXT(vm, args, argc, 0, "System.env");
  if (vm->has_error) return val_nil();
  const char *v = getenv(((Str *)nv.o)->bytes);
  if (!v) return val_nil();
  return val_obj((Obj *)str_new(vm, v, (int)strlen(v)));
}

static Value n_sys_env_or(VM *vm, Value *args, int argc) {
  Value nv = POR_ARG_TEXT(vm, args, argc, 0, "System.env_or");
  Value dv = POR_ARG_TEXT(vm, args, argc, 1, "System.env_or");
  if (vm->has_error) return val_nil();
  const char *v = getenv(((Str *)nv.o)->bytes);
  if (!v) return val_obj((Obj *)str_new(vm, ((Str *)dv.o)->bytes, ((Str *)dv.o)->len));
  return val_obj((Obj *)str_new(vm, v, (int)strlen(v)));
}

static Value n_sys_set_env(VM *vm, Value *args, int argc) {
  Value nv = POR_ARG_TEXT(vm, args, argc, 0, "System.set_env");
  Value vv = POR_ARG_TEXT(vm, args, argc, 1, "System.set_env");
  if (vm->has_error) return val_nil();
#ifdef _WIN32
  SetEnvironmentVariableA(((Str *)nv.o)->bytes, ((Str *)vv.o)->bytes);
  return val_nil();
#else
  if (setenv(((Str *)nv.o)->bytes, ((Str *)vv.o)->bytes, 1) != 0) {
    por_throw_msg(vm, "system", "System.set_env: %s", strerror(errno));
  }
  return val_nil();
#endif
}

static Value n_sys_unset_env(VM *vm, Value *args, int argc) {
  Value nv = POR_ARG_TEXT(vm, args, argc, 0, "System.unset_env");
  if (vm->has_error) return val_nil();
#ifndef _WIN32
  unsetenv(((Str *)nv.o)->bytes);
#else
  SetEnvironmentVariableA(((Str *)nv.o)->bytes, NULL);
#endif
  return val_nil();
}

/* sys_env_all() -> Map[Text, Text] of the whole environment */
static Value n_sys_env_all(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
  Map *m = map_new(vm, 32);
  vm_push(vm, val_obj((Obj *)m));
  for (char **e = environ; e && *e; e++) {
    const char *eq = strchr(*e, '=');
    if (!eq) continue;
    Str *k = str_new(vm, *e, (int)(eq - *e));
    vm_push(vm, val_obj((Obj *)k));
    Value v = val_obj((Obj *)str_new(vm, eq + 1, (int)strlen(eq + 1)));
    vm_push(vm, v);
    do { Value _v_ = vm_pop(vm); Value _k_ = vm_pop(vm); map_set(vm, m, _k_, _v_); } while (0);
  }
  vm_pop(vm);
  return val_obj((Obj *)m);
}

/* ---- host info ------------------------------------------------------------ */

static Value n_sys_platform(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
  const char *p =
#ifdef _WIN32
    "windows";
#elif defined(__APPLE__)
    "macos";
#elif defined(__linux__)
    "linux";
#elif defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    "bsd";
#else
    "posix";
#endif
  return val_obj((Obj *)str_new(vm, p, (int)strlen(p)));
}

static Value n_sys_arch(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
  const char *a =
#if defined(__x86_64__) || defined(_M_X64)
    "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    "arm64";
#elif defined(__i386__) || defined(_M_IX86)
    "x86";
#elif defined(__arm__)
    "arm";
#elif defined(__riscv)
    "riscv";
#else
    "unknown";
#endif
  return val_obj((Obj *)str_new(vm, a, (int)strlen(a)));
}

static Value n_sys_pid(VM *vm, Value *args, int argc) {
  (void)vm; (void)args; (void)argc;
  return val_int((int64_t)sys_getpid());
}

static Value n_sys_cwd(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
  char buf[4096];
  if (!sys_getcwd(buf, sizeof buf)) {
    por_throw_msg(vm, "system", "System.cwd: %s", strerror(errno));
    return val_nil();
  }
  return val_obj((Obj *)str_new(vm, buf, (int)strlen(buf)));
}

static Value n_sys_chdir(VM *vm, Value *args, int argc) {
  Value pv = POR_ARG_TEXT(vm, args, argc, 0, "System.chdir");
  if (vm->has_error) return val_nil();
#ifdef _WIN32
  if (_chdir(((Str *)pv.o)->bytes) != 0) { por_throw_msg(vm, "system", "System.chdir: %s", strerror(errno)); return val_nil(); }
#else
  if (chdir(((Str *)pv.o)->bytes) != 0) { por_throw_msg(vm, "system", "System.chdir: %s", strerror(errno)); return val_nil(); }
#endif
  return val_nil();
}

static Value n_sys_hostname(VM *vm, Value *args, int argc) {
  (void)vm; (void)args; (void)argc;
  char buf[256] = "";
#ifndef _WIN32
  if (gethostname(buf, sizeof buf - 1) != 0) buf[0] = 0;
#else
  DWORD n = (DWORD)sizeof buf;
  if (!GetComputerNameA(buf, &n)) buf[0] = 0;
#endif
  return val_obj((Obj *)str_new(vm, buf, (int)strlen(buf)));
}

static Value n_sys_cpu_count(VM *vm, Value *args, int argc) {
  (void)vm; (void)args; (void)argc;
#ifdef _WIN32
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  return val_int((int64_t)si.dwNumberOfProcessors);
#else
  long n = sysconf(_SC_NPROCESSORS_ONLN);
  return val_int(n > 0 ? (int64_t)n : 1);
#endif
}

/* ---- child processes ------------------------------------------------------ */

#ifndef _WIN32
/* Run argv[0] with argv (NULL-terminated), optionally capturing stdout and
 * stderr into separate pipes. Returns the exit status (or -signal) and
 * fills out/err (heap, caller frees). Returns -1 and sets errmsg on spawn
 * failure or timeout (killed with SIGKILL). */
static int run_child(char *const *argv, int timeout_ms, const char *stdin_data, int stdin_len,
                     char **out, int *outlen, char **errout, int *errlen, char *errmsg, size_t errsz) {
  int outp[2], errp[2], inp[2];
  if (pipe(outp) != 0) { snprintf(errmsg, errsz, "pipe: %s", strerror(errno)); return -1; }
  if (pipe(errp) != 0) { close(outp[0]); close(outp[1]); snprintf(errmsg, errsz, "pipe: %s", strerror(errno)); return -1; }
  if (pipe(inp) != 0) { close(outp[0]); close(outp[1]); close(errp[0]); close(errp[1]); snprintf(errmsg, errsz, "pipe: %s", strerror(errno)); return -1; }
  pid_t pid = fork();
  if (pid < 0) {
    snprintf(errmsg, errsz, "fork: %s", strerror(errno));
    close(outp[0]); close(outp[1]); close(errp[0]); close(errp[1]); close(inp[0]); close(inp[1]);
    return -1;
  }
  if (pid == 0) {
    /* child */
    dup2(inp[0], 0);
    dup2(outp[1], 1);
    dup2(errp[1], 2);
    close(inp[0]); close(inp[1]); close(outp[0]); close(outp[1]); close(errp[0]); close(errp[1]);
    execvp(argv[0], argv);
    /* exec failed: report on stderr and exit 127 (shell convention) */
    char msg[256];
    int n = snprintf(msg, sizeof msg, "execvp %s: %s\n", argv[0], strerror(errno));
    if (n > 0) { ssize_t w = write(2, msg, (size_t)n); (void)w; }
    _exit(127);
  }
  /* parent */
  close(inp[0]); close(outp[1]); close(errp[1]);
  if (stdin_data && stdin_len > 0) {
    if (write(inp[1], stdin_data, (size_t)stdin_len) < 0) { /* child may have exited early */ }
  }
  close(inp[1]);
  Buf bo; buf_init(&bo);
  Buf be; buf_init(&be);
  int fdo = outp[0], fde = errp[0];
  double deadline = por_monotonic() + (timeout_ms > 0 ? timeout_ms : 30000) / 1000.0;
  int timed_out = 0;
  for (;;) {
    struct pollfd pf[2];
    int npf = 0;
    if (fdo >= 0) { pf[npf].fd = fdo; pf[npf].events = POLLIN; pf[npf].revents = 0; npf++; }
    if (fde >= 0) { pf[npf].fd = fde; pf[npf].events = POLLIN; pf[npf].revents = 0; npf++; }
    if (npf == 0) break;
    int remain = (int)((deadline - por_monotonic()) * 1000);
    if (remain <= 0) { timed_out = 1; break; }
    int pr = poll(pf, (nfds_t)npf, remain > 200 ? 200 : remain);
    if (pr < 0 && errno == EINTR) continue;
    int idx = 0;
    if (fdo >= 0) {
      if (idx < npf && pf[idx].revents) {
        char tmp[8192];
        int n = (int)read(fdo, tmp, sizeof tmp);
        if (n > 0) buf_write(&bo, tmp, (size_t)n);
        else { close(fdo); fdo = -1; }
      }
      idx++;
    }
    if (fde >= 0) {
      if (idx < npf && pf[idx].revents) {
        char tmp[8192];
        int n = (int)read(fde, tmp, sizeof tmp);
        if (n > 0) buf_write(&be, tmp, (size_t)n);
        else { close(fde); fde = -1; }
      }
    }
  }
  if (fdo >= 0) close(fdo);
  if (fde >= 0) close(fde);
  int status = 0;
  if (timed_out) {
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    buf_free(&bo); buf_free(&be);
    snprintf(errmsg, errsz, "process timed out after %d ms", timeout_ms);
    return -1;
  }
  waitpid(pid, &status, 0);
  *out = bo.data ? bo.data : por_strdup("");
  *outlen = (int)bo.len;
  *errout = be.data ? be.data : por_strdup("");
  *errlen = (int)be.len;
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  return -(WTERMSIG(status));
}
#endif /* !_WIN32 */

/* sys_exec(argv_list[, options]) -> Map { ok, code, stdout, stderr }
 * argv_list: List[Text] where element 0 is the executable (PATH lookup,
 * no shell). options: Map { stdin: Text, timeout_ms: Int, cwd: Text, env: Map }.
 * No shell expansion: arguments are passed verbatim. */
static Value n_sys_exec(VM *vm, Value *args, int argc) {
  if (argc < 1 || !is_obj(args[0], OBJ_LIST)) {
    por_throw_msg(vm, "fault", "System.exec: expected a List[Text] argument");
    return val_nil();
  }
  List *l = (List *)args[0].o;
  if (l->len == 0) { por_throw_msg(vm, "fault", "System.exec: argv list is empty"); return val_nil(); }
  char **argv = por_calloc((size_t)l->len + 1, sizeof(char *));
  for (int i = 0; i < l->len; i++) {
    if (!is_obj(l->items[i], OBJ_STR)) {
      for (int k = 0; k < i; k++) free(argv[k]);
      free(argv);
      por_throw_msg(vm, "fault", "System.exec: argv elements must be Text");
      return val_nil();
    }
    argv[i] = ((Str *)l->items[i].o)->bytes;
  }
  argv[l->len] = NULL;
  int timeout_ms = 30000;
  const char *stdin_data = NULL;
  int stdin_len = 0;
  Value ov = argc > 1 ? args[1] : val_nil();
  if (is_obj(ov, OBJ_MAP)) {
    Map *m = (Map *)ov.o;
    for (int i = 0; i < m->cap; i++) {
      if (m->state[i] != 1 || !is_obj(m->keys[i], OBJ_STR)) continue;
      const char *k = ((Str *)m->keys[i].o)->bytes;
      Value v = m->vals[i];
      if (strcmp(k, "timeout_ms") == 0 && v.tag == VAL_INT) {
        if (v.i < 1 || v.i > 3600000) { free(argv); por_throw_msg(vm, "fault", "System.exec: timeout_ms must be 1..3600000"); return val_nil(); }
        timeout_ms = (int)v.i;
      } else if (strcmp(k, "stdin") == 0 && is_obj(v, OBJ_STR)) {
        stdin_data = ((Str *)v.o)->bytes;
        stdin_len = ((Str *)v.o)->len;
      }
    }
  }
#ifndef _WIN32
  char *out = NULL, *errout = NULL;
  int outlen = 0, errlen = 0;
  char errmsg[256] = "";
  int code = run_child(argv, timeout_ms, stdin_data, stdin_len, &out, &outlen, &errout, &errlen, errmsg, sizeof errmsg);
  free(argv);
  if (code == -1 && errmsg[0]) {
    por_throw_msg(vm, "system", "System.exec: %s", errmsg);
    return val_nil();
  }
  Map *rm = map_new(vm, 8);
  vm_push(vm, val_obj((Obj *)rm));
#define PUT(key, valv) do { \
    Str *ks = str_new(vm, (key), (int)strlen(key)); vm_push(vm, val_obj((Obj *)ks)); \
    Value vvv = (valv); vm_push(vm, vvv); \
    do { Value _v_ = vm_pop(vm); Value _k_ = vm_pop(vm); map_set(vm, rm, _k_, _v_); } while (0); } while (0)
  PUT("ok", val_bool(code == 0));
  PUT("code", val_int(code));
  PUT("stdout", val_obj((Obj *)str_new(vm, out ? out : "", outlen)));
  PUT("stderr", val_obj((Obj *)str_new(vm, errout ? errout : "", errlen)));
#undef PUT
  free(out);
  free(errout);
  vm_pop(vm);
  return val_obj((Obj *)rm);
#else
  free(argv);
  por_throw_msg(vm, "system", "System.exec: child processes are not implemented on Windows in this build");
  return val_nil();
#endif
}

/* sys_spawn(argv_list) -> Int pid (non-blocking background process).
 * No shell; stdout/stderr inherit the parent's streams. */
static Value n_sys_spawn(VM *vm, Value *args, int argc) {
  if (argc < 1 || !is_obj(args[0], OBJ_LIST)) {
    por_throw_msg(vm, "fault", "System.spawn: expected a List[Text] argument");
    return val_nil();
  }
  List *l = (List *)args[0].o;
  if (l->len == 0) { por_throw_msg(vm, "fault", "System.spawn: argv list is empty"); return val_nil(); }
  char **argv = por_calloc((size_t)l->len + 1, sizeof(char *));
  for (int i = 0; i < l->len; i++) {
    if (!is_obj(l->items[i], OBJ_STR)) {
      for (int k = 0; k < i; k++) free(argv[k]);
      free(argv);
      por_throw_msg(vm, "fault", "System.spawn: argv elements must be Text");
      return val_nil();
    }
    argv[i] = ((Str *)l->items[i].o)->bytes;
  }
  argv[l->len] = NULL;
#ifndef _WIN32
  pid_t pid = fork();
  if (pid < 0) {
    int e = errno;
    free(argv);
    por_throw_msg(vm, "system", "System.spawn: fork: %s", strerror(e));
    return val_nil();
  }
  if (pid == 0) {
    execvp(argv[0], argv);
    _exit(127);
  }
  free(argv);
  return val_int((int64_t)pid);
#else
  free(argv);
  por_throw_msg(vm, "system", "System.spawn: child processes are not implemented on Windows in this build");
  return val_nil();
#endif
}

/* sys_wait(pid[, timeout_ms]) -> Map { done, code }
 * Non-blocking when timeout_ms == 0; polls with WNOHANG. */
static Value n_sys_wait(VM *vm, Value *args, int argc) {
  Value pv = POR_ARG_INT(vm, args, argc, 0, "System.wait");
  if (vm->has_error) return val_nil();
  int timeout_ms = 0;
  if (argc > 1 && args[1].tag == VAL_INT) timeout_ms = (int)args[1].i;
#ifndef _WIN32
  int status = 0;
  double deadline = por_monotonic() + (timeout_ms > 0 ? timeout_ms : 0) / 1000.0;
  for (;;) {
    pid_t r = waitpid((pid_t)pv.i, &status, timeout_ms > 0 ? WNOHANG : WNOHANG);
    if (r == (pid_t)pv.i) {
      int code = WIFEXITED(status) ? WEXITSTATUS(status) : -(WTERMSIG(status));
      Map *m = map_new(vm, 4);
      vm_push(vm, val_obj((Obj *)m));
      Str *k1 = str_new(vm, "done", 4); vm_push(vm, val_obj((Obj *)k1));
      map_set(vm, m, vm_pop(vm), val_bool(1));
      Str *k2 = str_new(vm, "code", 4); vm_push(vm, val_obj((Obj *)k2));
      map_set(vm, m, vm_pop(vm), val_int(code));
      vm_pop(vm);
      return val_obj((Obj *)m);
    }
    if (r < 0) {
      Map *m = map_new(vm, 4);
      vm_push(vm, val_obj((Obj *)m));
      Str *k1 = str_new(vm, "done", 4); vm_push(vm, val_obj((Obj *)k1));
      map_set(vm, m, vm_pop(vm), val_bool(1));
      Str *k2 = str_new(vm, "code", 4); vm_push(vm, val_obj((Obj *)k2));
      map_set(vm, m, vm_pop(vm), val_int(-1));
      vm_pop(vm);
      return val_obj((Obj *)m);
    }
    if (por_monotonic() >= deadline) {
      Map *m = map_new(vm, 2);
      vm_push(vm, val_obj((Obj *)m));
      Str *k1 = str_new(vm, "done", 4); vm_push(vm, val_obj((Obj *)k1));
      map_set(vm, m, vm_pop(vm), val_bool(0));
      vm_pop(vm);
      return val_obj((Obj *)m);
    }
    por_sleep_ms(5);
  }
#else
  (void)pv;
  por_throw_msg(vm, "system", "System.wait: child processes are not implemented on Windows in this build");
  return val_nil();
#endif
}

int por_ext_sys_register(int abi) {
  if (abi != POR_EXT_ABI) return -1;
  int rc = 0;
  rc |= por_register("sys_args", n_sys_args, 0);
  rc |= por_register("sys_argv0", n_sys_argv0, 0);
  rc |= por_register("sys_env", n_sys_env, 1);
  rc |= por_register("sys_env_or", n_sys_env_or, 2);
  rc |= por_register("sys_set_env", n_sys_set_env, 2);
  rc |= por_register("sys_unset_env", n_sys_unset_env, 1);
  rc |= por_register("sys_env_all", n_sys_env_all, 0);
  rc |= por_register("sys_platform", n_sys_platform, 0);
  rc |= por_register("sys_arch", n_sys_arch, 0);
  rc |= por_register("sys_pid", n_sys_pid, 0);
  rc |= por_register("sys_cwd", n_sys_cwd, 0);
  rc |= por_register("sys_chdir", n_sys_chdir, 1);
  rc |= por_register("sys_hostname", n_sys_hostname, 0);
  rc |= por_register("sys_cpu_count", n_sys_cpu_count, 0);
  rc |= por_register("sys_exec", n_sys_exec, -1);
  rc |= por_register("sys_spawn", n_sys_spawn, 1);
  rc |= por_register("sys_wait", n_sys_wait, -1);
  return rc == 0 ? 0 : -1;
}
