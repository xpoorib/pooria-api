/* Cross-platform shims for the package/filesystem layer.
 *
 * Everything here is a no-op on POSIX. On Windows (_WIN32, MinGW-w64)
 * it papers over the three CRT differences the POORIA sources rely on:
 *   - mkdir takes one argument (no mode bits on NTFS via this CRT),
 *   - lstat does not exist (the installer never creates symlinks, so
 *     plain stat semantics are sufficient),
 *   - PATH_MAX may be undefined.
 *
 * Include this header AFTER the system headers in each .c file and
 * before any use of these names.
 */
#ifndef POR_PORTABLE_H
#define POR_PORTABLE_H

#include <limits.h>
#include <sys/stat.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifdef _WIN32
#include <direct.h>
#define mkdir(path, mode) _mkdir(path)
#ifndef S_ISLNK
#define S_ISLNK(mode) 0
#endif
#define lstat(path, buf) stat(path, buf)
#endif

#endif /* POR_PORTABLE_H */
