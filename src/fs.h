#ifndef POR_FS_H
#define POR_FS_H
/* Small portable filesystem helpers for the package manager.
 * Paths use '/' separators (accepted by the Windows C runtime too);
 * no symlink creation or following is ever performed. */

#include <stddef.h>

int fs_exists(const char *path);
int fs_is_dir(const char *path);
int fs_is_dir_nofollow(const char *path);
int fs_is_file(const char *path);
long fs_file_size(const char *path); /* -1 on error */

int fs_mkdir_p(const char *path); /* 0 on success */
char *fs_join(const char *a, const char *b); /* malloc'd "a/b" */
char *fs_dirname(const char *path);          /* malloc'd */
char *fs_basename(const char *path);         /* malloc'd */

/* Whole-file IO. read returns a malloc'd NUL-terminated buffer. */
char *fs_read_file(const char *path, size_t *out_len);
int fs_write_file(const char *path, const void *data, size_t len);

int fs_rename(const char *from, const char *to);
int fs_remove_file(const char *path);
int fs_rm_rf(const char *path); /* recursive; never follows symlinks */

/* Walk from_dir upwards looking for a marker file; returns the directory
 * containing it (malloc'd) or NULL. */
int fs_find_root(const char *from_dir, const char *marker, char **out_root);

/* $POORIA_HOME, else $HOME/.pooria, else $USERPROFILE/.pooria, else ./.pooria */
char *fs_pooria_home(void);

#endif
