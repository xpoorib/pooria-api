#define _POSIX_C_SOURCE 200809L /* mkdir/lstat/opendir under -std=c11 */
#include "fs.h"
#include "common.h"

#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "portable.h"

int fs_exists(const char *path) {
  struct stat st;
  return path && stat(path, &st) == 0;
}

int fs_is_dir(const char *path) {
  struct stat st;
  return path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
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

int fs_mkdir_p(const char *path) {
  if (!path || !*path) return -1;
  char *tmp = por_strdup(path);
  size_t n = strlen(tmp);
  while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;
  for (char *p = tmp + 1; *p; p++) {
    if (*p == '/') {
      *p = 0;
      if (mkdir(tmp, 0755) != 0 && errno != EEXIST) { free(tmp); return -1; }
      *p = '/';
    }
  }
  int rc = 0;
  if (mkdir(tmp, 0755) != 0 && errno != EEXIST) rc = -1;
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

int fs_write_file(const char *path, const void *data, size_t len) {
  FILE *f = fopen(path, "wb");
  if (!f) return -1;
  int rc = 0;
  if (len && fwrite(data, 1, len, f) != len) rc = -1;
  if (fclose(f) != 0) rc = -1;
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
