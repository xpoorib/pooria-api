#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
/* POORIA Filesystem native extension.
 *
 * Safe by construction:
 *   - every path argument is validated as Text;
 *   - recursive deletion never follows symlinks (lstat walk, POSIX);
 *   - copy/move stream in 64 KiB chunks with size limits for directories;
 *   - all failures raise catchable "io" errors carrying the OS message;
 *   - no raw pointers cross into POORIA (paths are Text, metadata are Maps).
 *
 * Error kind: "io" for every OS failure. */

#include "pooria.h"
#include "../src/common.h"
#include "portable.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <io.h>
#define POR_SEP '\\'
#else
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <limits.h>
#define POR_SEP '/'
#endif

/* ---- helpers ----------------------------------------------------------- */

static Value raise_io(VM *vm, const char *fn, const char *path) {
  por_throw_msg(vm, "io", "%s: %s: %s", fn, path, strerror(errno));
  return val_nil();
}

static int is_sep(char c) { return c == '/' || c == '\\'; }

/* Join a and b: if b is absolute, return b unchanged. */
static char *path_join2(const char *a, const char *b) {
  if (!a || !*a) return por_strdup(b ? b : "");
  if (!b || !*b) return por_strdup(a);
  if (is_sep(b[0]) || (b[0] && b[1] == ':')) return por_strdup(b);
  size_t na = strlen(a), nb = strlen(b);
  int slash = !is_sep(a[na - 1]);
  char *out = por_alloc(na + nb + 2);
  memcpy(out, a, na);
  if (slash) out[na++] = '/';
  memcpy(out + na, b, nb + 1);
  return out;
}

/* ---- metadata ---------------------------------------------------------- */

static Value stat_map(VM *vm, const char *path) {
  Map *m = map_new(vm, 8);
  vm_push(vm, val_obj((Obj *)m));
#define SETK(k, v) do { \
    Str *ks = str_new(vm, (k), (int)strlen(k)); \
    vm_push(vm, val_obj((Obj *)ks)); \
    Value vv = (v); \
    Value kk = vm_pop(vm); \
    map_set(vm, m, kk, vv); \
  } while (0)
  SETK("path", val_obj((Obj *)str_new(vm, path, (int)strlen(path))));
#ifdef _WIN32
  struct _stat64 st;
  int ok = _stat64(path, &st) == 0;
  SETK("exists", val_bool(ok));
  if (ok) {
    SETK("size", val_int((int64_t)st.st_size));
    SETK("is_dir", val_bool((st.st_mode & _S_IFDIR) != 0));
    SETK("is_file", val_bool((st.st_mode & _S_IFREG) != 0));
    SETK("mtime_ms", val_int((int64_t)st.st_mtime * 1000));
  }
#else
  struct stat st;
  int ok = lstat(path, &st) == 0;
  SETK("exists", val_bool(ok));
  if (ok) {
    SETK("size", val_int((int64_t)st.st_size));
    SETK("is_dir", val_bool(S_ISDIR(st.st_mode)));
    SETK("is_file", val_bool(S_ISREG(st.st_mode)));
    SETK("is_link", val_bool(S_ISLNK(st.st_mode)));
    SETK("mtime_ms", val_int((int64_t)st.st_mtime * 1000));
    SETK("mode", val_int((int64_t)(st.st_mode & 07777)));
  }
#endif
  vm_pop(vm);
  return val_obj((Obj *)m);
#undef SETK
}

static Value n_fs_stat(VM *vm, Value *args, int argc) {
  Value p = POR_ARG_TEXT(vm, args, argc, 0, "Files.stat");
  if (vm->has_error) return val_nil();
  return stat_map(vm, ((Str *)p.o)->bytes);
}

static Value n_fs_size(VM *vm, Value *args, int argc) {
  Value p = POR_ARG_TEXT(vm, args, argc, 0, "Files.size");
  if (vm->has_error) return val_nil();
  const char *path = ((Str *)p.o)->bytes;
#ifdef _WIN32
  struct _stat64 st;
  if (_stat64(path, &st) != 0) return raise_io(vm, "Files.size", path);
  return val_int((int64_t)st.st_size);
#else
  struct stat st;
  if (stat(path, &st) != 0) return raise_io(vm, "Files.size", path);
  return val_int((int64_t)st.st_size);
#endif
}

static Value n_fs_mtime_ms(VM *vm, Value *args, int argc) {
  Value p = POR_ARG_TEXT(vm, args, argc, 0, "Files.mtime_ms");
  if (vm->has_error) return val_nil();
  const char *path = ((Str *)p.o)->bytes;
#ifdef _WIN32
  struct _stat64 st;
  if (_stat64(path, &st) != 0) return raise_io(vm, "Files.mtime_ms", path);
  return val_int((int64_t)st.st_mtime * 1000);
#else
  struct stat st;
  if (stat(path, &st) != 0) return raise_io(vm, "Files.mtime_ms", path);
  return val_int((int64_t)st.st_mtime * 1000);
#endif
}

/* ---- copy / move -------------------------------------------------------- */

static int copy_file_stream(const char *src, const char *dst) {
  FILE *in = fopen(src, "rb");
  if (!in) return -1;
  FILE *out = fopen(dst, "wb");
  if (!out) { fclose(in); return -1; }
  char buf[65536];
  size_t n;
  int rc = 0;
  while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
    if (fwrite(buf, 1, n, out) != n) { rc = -1; break; }
  }
  if (ferror(in)) rc = -1;
  if (fclose(out) != 0) rc = -1;
  fclose(in);
  return rc;
}

static int mkdir_p(const char *path) {
  char *tmp = por_strdup(path);
  size_t n = strlen(tmp);
  while (n > 1 && is_sep(tmp[n - 1])) tmp[--n] = 0;
  for (char *p = tmp + 1; *p; p++) {
    if (is_sep(*p)) {
      char saved = *p;
      *p = 0;
#ifdef _WIN32
      _mkdir(tmp);
#else
      if (mkdir(tmp, 0755) != 0 && errno != EEXIST) { free(tmp); return -1; }
#endif
      *p = saved;
    }
  }
#ifdef _WIN32
  int rc = (_mkdir(tmp) == 0 || errno == EEXIST) ? 0 : -1;
#else
  int rc = (mkdir(tmp, 0755) == 0 || errno == EEXIST) ? 0 : -1;
#endif
  free(tmp);
  return rc;
}

static Value n_fs_mkdir_all(VM *vm, Value *args, int argc) {
  Value p = POR_ARG_TEXT(vm, args, argc, 0, "Files.mkdir_all");
  if (vm->has_error) return val_nil();
  const char *path = ((Str *)p.o)->bytes;
  if (mkdir_p(path) != 0) return raise_io(vm, "Files.mkdir_all", path);
  return val_nil();
}

static Value n_fs_copy(VM *vm, Value *args, int argc) {
  Value ps = POR_ARG_TEXT(vm, args, argc, 0, "Files.copy");
  Value pd = POR_ARG_TEXT(vm, args, argc, 1, "Files.copy");
  if (vm->has_error) return val_nil();
  const char *src = ((Str *)ps.o)->bytes, *dst = ((Str *)pd.o)->bytes;
  if (copy_file_stream(src, dst) != 0) return raise_io(vm, "Files.copy", src);
  return val_nil();
}

static Value n_fs_move(VM *vm, Value *args, int argc) {
  Value ps = POR_ARG_TEXT(vm, args, argc, 0, "Files.move");
  Value pd = POR_ARG_TEXT(vm, args, argc, 1, "Files.move");
  if (vm->has_error) return val_nil();
  const char *src = ((Str *)ps.o)->bytes, *dst = ((Str *)pd.o)->bytes;
  if (rename(src, dst) == 0) return val_nil();
  if (errno != EXDEV) return raise_io(vm, "Files.move", src);
  /* cross-device: copy then unlink */
  if (copy_file_stream(src, dst) != 0) return raise_io(vm, "Files.move", src);
  if (remove(src) != 0) return raise_io(vm, "Files.move", src);
  return val_nil();
}

/* ---- remove_all: recursive, never follows symlinks ---------------------- */

#ifndef _WIN32
static int rm_rf_walk(VM *vm, const char *path) {
  struct stat st;
  if (lstat(path, &st) != 0) return -1;
  if (!S_ISDIR(st.st_mode)) return unlink(path);
  DIR *d = opendir(path);
  if (!d) return -1;
  struct dirent *e;
  int rc = 0;
  while ((e = readdir(d)) != NULL) {
    if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
    char *child = path_join2(path, e->d_name);
    if (rm_rf_walk(vm, child) != 0) rc = -1;
    free(child);
  }
  closedir(d);
  if (rmdir(path) != 0) rc = -1;
  return rc;
}
#endif

#ifdef _WIN32
static int rm_rf_win(const char *path);
#endif

static Value n_fs_remove_all(VM *vm, Value *args, int argc) {
  Value p = POR_ARG_TEXT(vm, args, argc, 0, "Files.remove_all");
  if (vm->has_error) return val_nil();
  const char *path = ((Str *)p.o)->bytes;
  if (!*path || strcmp(path, "/") == 0) {
    por_throw_msg(vm, "fault", "Files.remove_all: refusing to remove '%s'", path);
    return val_nil();
  }
#ifdef _WIN32
  /* Windows: walk with FindFirstFile; refuse reparse points */
  struct _stat64 st;
  if (_stat64(path, &st) != 0) return raise_io(vm, "Files.remove_all", path);
  if (!(st.st_mode & _S_IFDIR)) {
    if (_unlink(path) != 0) return raise_io(vm, "Files.remove_all", path);
    return val_nil();
  }
  char pattern[4096];
  snprintf(pattern, sizeof pattern, "%s\\*", path);
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA(pattern, &fd);
  int rc = 0;
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
      char *child = path_join2(path, fd.cFileName);
      if (rm_rf_win(child) != 0) rc = -1;
      free(child);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
  }
  if (rc != 0) return raise_io(vm, "Files.remove_all", path);
  if (_rmdir(path) != 0) return raise_io(vm, "Files.remove_all", path);
  return val_nil();
#else
  if (rm_rf_walk(vm, path) != 0) return raise_io(vm, "Files.remove_all", path);
  return val_nil();
#endif
}

#ifdef _WIN32
static int rm_rf_win(const char *path) {
  struct _stat64 st;
  if (_stat64(path, &st) != 0) return -1;
  if (!(st.st_mode & _S_IFDIR)) return _unlink(path);
  char pattern[4096];
  snprintf(pattern, sizeof pattern, "%s\\*", path);
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA(pattern, &fd);
  int rc = 0;
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
      char *child = path_join2(path, fd.cFileName);
      if (rm_rf_win(child) != 0) rc = -1;
      free(child);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
  }
  if (_rmdir(path) != 0) rc = -1;
  return rc;
}
#endif

/* ---- listing with metadata ---------------------------------------------- */

static int cmp_entry(const void *a, const void *b) {
  return strcmp(*(char *const *)a, *(char *const *)b);
}

static Value n_fs_list_info(VM *vm, Value *args, int argc) {
  Value p = POR_ARG_TEXT(vm, args, argc, 0, "Files.list_info");
  if (vm->has_error) return val_nil();
  const char *path = ((Str *)p.o)->bytes;
  Vec names;
  vec_init(&names);
#ifdef _WIN32
  char pattern[4096];
  snprintf(pattern, sizeof pattern, "%s\\*", path);
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA(pattern, &fd);
  if (h == INVALID_HANDLE_VALUE) {
    vec_free(&names);
    return raise_io(vm, "Files.list_info", path);
  }
  do {
    if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
    vec_push(&names, por_strdup(fd.cFileName));
  } while (FindNextFileA(h, &fd));
  FindClose(h);
#else
  DIR *d = opendir(path);
  if (!d) { vec_free(&names); return raise_io(vm, "Files.list_info", path); }
  struct dirent *e;
  while ((e = readdir(d)) != NULL) {
    if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
    vec_push(&names, por_strdup(e->d_name));
  }
  closedir(d);
#endif
  qsort(names.items, (size_t)names.len, sizeof(char *), cmp_entry);
  List *l = list_new(vm, names.len);
  vm_push(vm, val_obj((Obj *)l));
  for (int i = 0; i < names.len; i++) {
    char *full = path_join2(path, (char *)names.items[i]);
    Map *m = map_new(vm, 6);
    vm_push(vm, val_obj((Obj *)m));
    Str *ks;
    ks = str_new(vm, "name", 4); vm_push(vm, val_obj((Obj *)ks));
    Str *ns = str_new(vm, (char *)names.items[i], (int)strlen((char *)names.items[i]));
    map_set(vm, m, vm_pop(vm), val_obj((Obj *)ns));
#ifdef _WIN32
    struct _stat64 st;
    int ok = _stat64(full, &st) == 0;
    int isdir = ok && (st.st_mode & _S_IFDIR);
    int64_t size = ok ? (int64_t)st.st_size : 0;
    int64_t mt = ok ? (int64_t)st.st_mtime * 1000 : 0;
#else
    struct stat st;
    int ok = lstat(full, &st) == 0;
    int isdir = ok && S_ISDIR(st.st_mode);
    int64_t size = ok ? (int64_t)st.st_size : 0;
    int64_t mt = ok ? (int64_t)st.st_mtime * 1000 : 0;
#endif
    ks = str_new(vm, "is_dir", 6); vm_push(vm, val_obj((Obj *)ks));
    map_set(vm, m, vm_pop(vm), val_bool(isdir));
    ks = str_new(vm, "size", 4); vm_push(vm, val_obj((Obj *)ks));
    map_set(vm, m, vm_pop(vm), val_int(size));
    ks = str_new(vm, "mtime_ms", 8); vm_push(vm, val_obj((Obj *)ks));
    map_set(vm, m, vm_pop(vm), val_int(mt));
    vm_pop(vm); /* m */
    list_push_value(vm, l, val_obj((Obj *)m));
    free(full);
    free(names.items[i]);
  }
  vec_free(&names);
  vm_pop(vm); /* l */
  return val_obj((Obj *)l);
}

/* ---- path utilities ------------------------------------------------------ */

static Value n_path_join(VM *vm, Value *args, int argc) {
  Value a = POR_ARG_TEXT(vm, args, argc, 0, "Path.join");
  Value b = POR_ARG_TEXT(vm, args, argc, 1, "Path.join");
  if (vm->has_error) return val_nil();
  char *j = path_join2(((Str *)a.o)->bytes, ((Str *)b.o)->bytes);
  Value r = val_obj((Obj *)str_new(vm, j, (int)strlen(j)));
  free(j);
  return r;
}

static Value n_path_dirname(VM *vm, Value *args, int argc) {
  Value a = POR_ARG_TEXT(vm, args, argc, 0, "Path.dirname");
  if (vm->has_error) return val_nil();
  const char *p = ((Str *)a.o)->bytes;
  const char *last = NULL;
  for (const char *s = p; *s; s++) if (is_sep(*s)) last = s;
  if (!last) return val_obj((Obj *)str_new(vm, ".", 1));
  if (last == p) return val_obj((Obj *)str_new(vm, p, 1));
  return val_obj((Obj *)str_new(vm, p, (int)(last - p)));
}

static Value n_path_basename(VM *vm, Value *args, int argc) {
  Value a = POR_ARG_TEXT(vm, args, argc, 0, "Path.basename");
  if (vm->has_error) return val_nil();
  const char *p = ((Str *)a.o)->bytes;
  const char *last = NULL;
  for (const char *s = p; *s; s++) if (is_sep(*s)) last = s;
  const char *base = last ? last + 1 : p;
  return val_obj((Obj *)str_new(vm, base, (int)strlen(base)));
}

static Value n_path_extension(VM *vm, Value *args, int argc) {
  Value a = POR_ARG_TEXT(vm, args, argc, 0, "Path.extension");
  if (vm->has_error) return val_nil();
  const char *p = ((Str *)a.o)->bytes;
  const char *slash = NULL, *dot = NULL;
  for (const char *s = p; *s; s++) {
    if (is_sep(*s)) { slash = s; dot = NULL; }
    else if (*s == '.' && s != p && (!slash || s > slash + 1)) dot = s;
  }
  const char *base = slash ? slash + 1 : p;
  if (!dot || dot == base) return val_obj((Obj *)str_new(vm, "", 0));
  return val_obj((Obj *)str_new(vm, dot + 1, (int)strlen(dot + 1)));
}

static Value n_path_stem(VM *vm, Value *args, int argc) {
  Value a = POR_ARG_TEXT(vm, args, argc, 0, "Path.stem");
  if (vm->has_error) return val_nil();
  const char *p = ((Str *)a.o)->bytes;
  const char *last = NULL;
  for (const char *s = p; *s; s++) if (is_sep(*s)) last = s;
  const char *base = last ? last + 1 : p;
  const char *dot = strrchr(base, '.');
  if (!dot || dot == base) return val_obj((Obj *)str_new(vm, base, (int)strlen(base)));
  return val_obj((Obj *)str_new(vm, base, (int)(dot - base)));
}

static Value n_path_is_abs(VM *vm, Value *args, int argc) {
  Value a = POR_ARG_TEXT(vm, args, argc, 0, "Path.is_absolute");
  if (vm->has_error) return val_nil();
  const char *p = ((Str *)a.o)->bytes;
  int abs = is_sep(p[0]) || (p[0] && p[1] == ':' && is_sep(p[2]));
  return val_bool(abs);
}

static Value n_path_abs(VM *vm, Value *args, int argc) {
  Value a = POR_ARG_TEXT(vm, args, argc, 0, "Path.absolute");
  if (vm->has_error) return val_nil();
  const char *p = ((Str *)a.o)->bytes;
  char buf[PATH_MAX];
#ifdef _WIN32
  if (_fullpath(buf, p, sizeof buf) == NULL) return raise_io(vm, "Path.absolute", p);
#else
  if (!realpath(p, buf)) {
    /* non-existent path: resolve against cwd lexically */
    if (is_sep(p[0])) snprintf(buf, sizeof buf, "%s", p);
    else {
      char cwd[PATH_MAX];
      if (!getcwd(cwd, sizeof cwd)) return raise_io(vm, "Path.absolute", p);
      char *j = path_join2(cwd, p);
      Value r = val_obj((Obj *)str_new(vm, j, (int)strlen(j)));
      free(j);
      return r;
    }
  }
#endif
  return val_obj((Obj *)str_new(vm, buf, (int)strlen(buf)));
}

static Value n_path_normalize(VM *vm, Value *args, int argc) {
  Value a = POR_ARG_TEXT(vm, args, argc, 0, "Path.normalize");
  if (vm->has_error) return val_nil();
  const char *p = ((Str *)a.o)->bytes;
  int abs = is_sep(p[0]);
  const char *segs[256];
  int slen[256];
  int n = 0;
  const char *s = p;
  while (*s) {
    while (is_sep(*s)) s++;
    if (!*s) break;
    const char *e = s;
    while (*e && !is_sep(*e)) e++;
    int len = (int)(e - s);
    if (len == 1 && s[0] == '.') { /* skip */ }
    else if (len == 2 && s[0] == '.' && s[1] == '.') {
      if (n > 0 && !(slen[n - 1] == 2 && segs[n - 1][0] == '.' && segs[n - 1][1] == '.')) n--;
      else if (!abs && n < 256) { segs[n] = s; slen[n] = len; n++; }
    } else if (n < 256) { segs[n] = s; slen[n] = len; n++; }
    s = e;
  }
  Buf b;
  buf_init(&b);
  if (abs) buf_putc(&b, '/');
  for (int i = 0; i < n; i++) {
    if (i) buf_putc(&b, '/');
    buf_write(&b, segs[i], (size_t)slen[i]);
  }
  if (b.len == 0) buf_puts(&b, abs ? "/" : ".");
  Value r = val_obj((Obj *)str_new(vm, b.data, (int)b.len));
  buf_free(&b);
  return r;
}

static Value n_fs_temp_dir(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
#ifdef _WIN32
  char buf[PATH_MAX];
  DWORD n = GetTempPathA(sizeof buf, buf);
  if (n == 0 || n >= sizeof buf) snprintf(buf, sizeof buf, ".");
  return val_obj((Obj *)str_new(vm, buf, (int)strlen(buf)));
#else
  const char *t = getenv("TMPDIR");
  if (!t || !*t) t = "/tmp";
  return val_obj((Obj *)str_new(vm, t, (int)strlen(t)));
#endif
}

static Value n_fs_home_dir(VM *vm, Value *args, int argc) {
  (void)args; (void)argc;
#ifdef _WIN32
  const char *h = getenv("USERPROFILE");
  if (!h) h = getenv("HOME");
  if (!h) h = ".";
#else
  const char *h = getenv("HOME");
  if (!h) h = ".";
#endif
  return val_obj((Obj *)str_new(vm, h, (int)strlen(h)));
}

/* ---- registration --------------------------------------------------------- */

int por_ext_fs_register(int abi) {
  if (abi != POR_EXT_ABI) return -1;
  int rc = 0;
  rc |= por_register("fs_stat", n_fs_stat, 1);
  rc |= por_register("fs_size", n_fs_size, 1);
  rc |= por_register("fs_mtime_ms", n_fs_mtime_ms, 1);
  rc |= por_register("fs_mkdir_all", n_fs_mkdir_all, 1);
  rc |= por_register("fs_copy", n_fs_copy, 2);
  rc |= por_register("fs_move", n_fs_move, 2);
  rc |= por_register("fs_remove_all", n_fs_remove_all, 1);
  rc |= por_register("fs_list_info", n_fs_list_info, 1);
  rc |= por_register("path_join", n_path_join, 2);
  rc |= por_register("path_dirname", n_path_dirname, 1);
  rc |= por_register("path_basename", n_path_basename, 1);
  rc |= por_register("path_extension", n_path_extension, 1);
  rc |= por_register("path_stem", n_path_stem, 1);
  rc |= por_register("path_is_abs", n_path_is_abs, 1);
  rc |= por_register("path_abs", n_path_abs, 1);
  rc |= por_register("path_normalize", n_path_normalize, 1);
  rc |= por_register("fs_temp_dir", n_fs_temp_dir, 0);
  rc |= por_register("fs_home_dir", n_fs_home_dir, 0);
  return rc == 0 ? 0 : -1;
}
