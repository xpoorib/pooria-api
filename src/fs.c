#define _POSIX_C_SOURCE 200809L /* mkdir/lstat/opendir under -std=c11 */
#include "fs.h"
#include "common.h"

#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "portable.h"

#ifdef _WIN32
#include <process.h>
#define fs_getpid() _getpid()
#else
#define fs_getpid() getpid()
#endif
/* unlink() is portable across the POSIX and MinGW CRT builds used here */
#define fs_unlink(p) unlink(p)

int fs_exists(const char *path) {
  struct stat st;
  return path && stat(path, &st) == 0;
}

int fs_is_dir(const char *path) {
  struct stat st;
  return path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* True only for a real directory, not a symlink to one (lstat). Used by
 * recursive tree walkers so `ln -s .. loop` cannot recurse forever. */
int fs_is_dir_nofollow(const char *path) {
  struct stat st;
  return path && lstat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

int fs_is_file(const char *path) {
  struct stat st;
  return path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

long fs_file_size(const char *path) {
  struct stat st;
  if (!path || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return -1;
  return (long)st.st_size;
}

/* mkdir one level: success if it now exists, but only when it is a real
 * directory. A regular file (or symlink to non-dir) at that path is an
 * error — previously EEXIST was accepted blindly, so `fs_mkdir_p("x")`
 * "succeeded" when `x` was a file, and later writes failed confusingly. */
static int mkdir_one(const char *path) {
  if (mkdir(path, 0755) == 0) return 0;
  if (errno != EEXIST) return -1;
  return fs_is_dir(path) ? 0 : -1;
}

int fs_mkdir_p(const char *path) {
  if (!path || !*path) return -1;
  char *tmp = por_strdup(path);
  size_t n = strlen(tmp);
  while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;
  char *p = tmp + 1;
#ifdef _WIN32
  /* "C:/x/y" — the drive designator is not a directory: mkdir("C") fails
   * with EACCES and every extraction under a drive-rooted temp path died
   * with "cannot create destination directory". Start past "C:/". */
  if (tmp[0] && tmp[1] == ':' && (tmp[2] == '/' || tmp[2] == '\\')) p = tmp + 3;
#endif
  for (; *p; p++) {
    if (*p == '/') {
      *p = 0;
      if (mkdir_one(tmp) != 0) { free(tmp); return -1; }
      *p = '/';
    }
  }
  int rc = mkdir_one(tmp);
  free(tmp);
  return rc;
}

char *fs_join(const char *a, const char *b) {
  if (!a || !*a) return por_strdup(b ? b : "");
  if (!b || !*b) return por_strdup(a);
  size_t na = strlen(a), nb = strlen(b);
  int need_slash = (a[na - 1] != '/');
  char *out = por_alloc(na + nb + 2);
  memcpy(out, a, na);
  if (need_slash) out[na++] = '/';
  memcpy(out + na, b, nb + 1);
  return out;
}

char *fs_dirname(const char *path) {
  if (!path || !*path) return por_strdup(".");
  const char *slash = strrchr(path, '/');
  if (!slash) return por_strdup(".");
  if (slash == path) return por_strdup("/");
  return por_strndup(path, (size_t)(slash - path));
}

char *fs_basename(const char *path) {
  if (!path || !*path) return por_strdup("");
  const char *slash = strrchr(path, '/');
  return por_strdup(slash ? slash + 1 : path);
}

char *fs_read_file(const char *path, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
  long sz = ftell(f);
  if (sz < 0) { fclose(f); return NULL; }
  if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
  char *buf = por_alloc((size_t)sz + 1);
  if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
    fclose(f);
    free(buf);
    return NULL;
  }
  fclose(f);
  buf[sz] = 0;
  if (out_len) *out_len = (size_t)sz;
  return buf;
}

/* Write via a sibling temp file + rename so readers never observe a
 * half-written manifest/lockfile/extracted entry. The temp name lives in
 * the target directory (same filesystem, so rename is atomic). */
int fs_write_file(const char *path, const void *data, size_t len) {
  if (!path || !*path) return -1;
  static unsigned long seq = 0;
  size_t plen = strlen(path);
  char *tmp = por_alloc(plen + 48);
  snprintf(tmp, plen + 48, "%s.pooria-tmp.%ld.%lu", path,
           (long)fs_getpid(), ++seq);
  FILE *f = fopen(tmp, "wb");
  if (!f) { free(tmp); return -1; }
  int rc = 0;
  if (len && fwrite(data, 1, len, f) != len) rc = -1;
  if (fclose(f) != 0) rc = -1;
  if (rc == 0 && rename(tmp, path) != 0) {
#ifdef _WIN32
    /* The Windows CRT rename() fails if the destination already exists;
     * remove it and retry (a small non-atomic window, POSIX unaffected). */
    fs_unlink(path);
    if (rename(tmp, path) != 0) rc = -1;
#else
    rc = -1;
#endif
  }
  if (rc != 0) fs_unlink(tmp);
  free(tmp);
  return rc;
}

int fs_rename(const char *from, const char *to) {
  return rename(from, to) == 0 ? 0 : -1;
}

int fs_remove_file(const char *path) {
  return unlink(path) == 0 ? 0 : -1;
}

int fs_rm_rf(const char *path) {
  struct stat st;
  if (lstat(path, &st) != 0) return fs_exists(path) ? -1 : 0; /* already gone */
  if (S_ISLNK(st.st_mode) || S_ISREG(st.st_mode)) return fs_remove_file(path);
  if (!S_ISDIR(st.st_mode)) return -1;
  DIR *d = opendir(path);
  if (!d) return -1;
  struct dirent *e;
  int rc = 0;
  while ((e = readdir(d)) != NULL) {
    if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
    char *child = fs_join(path, e->d_name);
    if (fs_rm_rf(child) != 0) rc = -1;
    free(child);
  }
  closedir(d);
  if (rmdir(path) != 0) rc = -1;
  return rc;
}

int fs_find_root(const char *from_dir, const char *marker, char **out_root) {
  char *dir = por_strdup(from_dir && *from_dir ? from_dir : ".");
  for (int depth = 0; depth < 64; depth++) {
    char *m = fs_join(dir, marker);
    int hit = fs_is_file(m);
    free(m);
    if (hit) { *out_root = dir; return 0; }
    char *parent = fs_dirname(dir);
    if (strcmp(parent, dir) == 0) { free(parent); break; }
    free(dir);
    dir = parent;
  }
  free(dir);
  return -1;
}

char *fs_pooria_home(void) {
  const char *env = getenv("POORIA_HOME");
  if (env && *env) return por_strdup(env);
  const char *home = getenv("HOME");
  if (!home || !*home) home = getenv("USERPROFILE");
  if (!home || !*home) home = ".";
  return fs_join(home, ".pooria");
}
