#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* expose strcasecmp/strcasestr/_SC_* under -std=c11 */
#endif
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
/* POORIA SDK subcommands: project entry resolution, dev loop, static site
 * server, documentation generator, environment doctor, database CLI,
 * lint and clean. These build on the existing compiler, package manager
 * and extension runtime; nothing here bypasses them. */
#include "sdk.h"

#include "common.h"
#include "compile.h"
#include "fs.h"
#include "manifest.h"
#include "pkgman.h"
#include "vm.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#define sdk_sleep_ms(ms) Sleep((DWORD)(ms))
#else
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
static void sdk_sleep_ms(int ms) { struct timespec ts; ts.tv_sec = ms / 1000; ts.tv_nsec = (long)(ms % 1000) * 1000000L; nanosleep(&ts, NULL); }
#endif

extern void por_runtime_init(void);
extern const NativeEntry *native_find(const char *name);
extern const void *por_lookup_native(const char *name);

/* ---- small helpers ------------------------------------------------------- */

static int has_suffix(const char *s, const char *suf) {
  size_t n = strlen(s), m = strlen(suf);
  return n >= m && strcmp(s + n - m, suf) == 0;
}

static int file_exists(const char *p) { return fs_is_file(p) && fs_exists(p); }

/* Recursively collect files with one of two suffixes (NULL allowed). */
static void sdk_walk(const char *dir, const char *s1, const char *s2, Vec *out) {
#ifdef _WIN32
  (void)dir; (void)s1; (void)s2; (void)out;
#else
  DIR *d = opendir(dir);
  if (!d) return;
  struct dirent *e;
  while ((e = readdir(d)) != NULL) {
    if (e->d_name[0] == '.') continue;
    char *path = fs_join(dir, e->d_name);
    if (!path) continue;
    if (fs_is_dir_nofollow(path)) {
      sdk_walk(path, s1, s2, out);
      free(path);
    } else if ((s1 && has_suffix(path, s1)) || (s2 && has_suffix(path, s2))) {
      vec_push(out, path);
    } else {
      free(path);
    }
  }
  closedir(d);
#endif
}

static double sdk_mtime(const char *p) {
#ifndef _WIN32
  struct stat st;
  if (stat(p, &st) != 0) return -1;
#ifdef __APPLE__
  return (double)st.st_mtime + (double)st.st_mtimespec.tv_nsec / 1e9;
#else
  return (double)st.st_mtime + (double)st.st_mtim.tv_nsec / 1e9;
#endif
#else
  (void)p;
  return -1;
#endif
}

/* ---- entry resolution ------------------------------------------------------ */

char *sdk_resolve_entry(const char *explicit_path, char *err, size_t errsz) {
  if (explicit_path && explicit_path[0]) {
    if (!file_exists(explicit_path)) {
      snprintf(err, errsz, "file not found: %s", explicit_path);
      return NULL;
    }
    return por_strdup(explicit_path);
  }
  char *root = pkg_project_root(NULL);
  char *base = root ? root : por_strdup(".");
  if (root) {
    char *mp = fs_join(root, "pooria.json");
    Manifest m;
    char merr[256] = "";
    if (fs_exists(mp) && manifest_load(mp, &m, merr, sizeof merr) == 0) {
      const char *mainp = m.main && m.main[0] ? m.main : MANIFEST_DEFAULT_MAIN;
      char *cand = fs_join(root, mainp);
      int ok = file_exists(cand);
      manifest_free(&m);
      free(mp);
      if (ok) {
        free(base);
        return cand;
      }
      free(cand);
    } else {
      free(mp);
    }
  }
  const char *cands[] = {"src/main.pooria", "src/main.por", "main.pooria", "main.por"};
  for (size_t i = 0; i < sizeof cands / sizeof cands[0]; i++) {
    char *c = fs_join(base, cands[i]);
    if (file_exists(c)) {
      free(base);
      return c;
    }
    free(c);
  }
  free(base);
  snprintf(err, errsz,
           "no entry file found (expected src/main.pooria/src/main.por or "
           "main.pooria/main.por, or a "
           "\"main\" field in pooria.json; pass a file explicitly)");
  return NULL;
}

/* ---- compile + run -------------------------------------------------------- */

static int sdk_run_file(const char *path) {
  CompileSession cs;
  cs_init(&cs);
  char *err = NULL;
  Image *im = cs_compile_file(&cs, path, &err);
  if (!im) {
    diags_print(&cs.errs, stderr);
    if (cs.errs.len == 0) fprintf(stderr, "pooria: %s\n", err ? err : "compile failed");
    free(err);
    cs_free(&cs);
    return 1;
  }
  free(err);
  char *verr = NULL;
  VM *vm = vm_create(im, &verr);
  if (!vm) {
    fprintf(stderr, "pooria: %s\n", verr ? verr : "vm init failed");
    free(verr);
    cs_free(&cs);
    return 1;
  }
  free(verr);
  char *runerr = NULL;
  int rc = vm_run_program(vm, &runerr);
  int code = 0;
  if (rc != 0) {
    fprintf(stderr, "%s\n", runerr ? runerr : "runtime error");
    code = 1;
  } else if (vm->exit_requested) {
    code = vm->exit_code;
  }
  free(runerr);
  vm_destroy(vm);
  cs_free(&cs);
  return code;
}

/* ---- por dev --------------------------------------------------------------- */

int sdk_dev(int argc, char **argv) {
  const char *entry = NULL;
  int watch = 0;
  const char *runargs[64];
  int nrunargs = 0;
  int passthrough = 0;
  for (int i = 0; i < argc; i++) {
    const char *a = argv[i];
    if (passthrough) {
      if (nrunargs < 64) runargs[nrunargs++] = a;
      continue;
    }
    if (strcmp(a, "--") == 0) { passthrough = 1; continue; }
    if (strcmp(a, "--watch") == 0 || strcmp(a, "-w") == 0) watch = 1;
    else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
      printf("usage: por dev [entry] [--watch] [-- args...]\n"
             "  compiles and runs the project entry (pooria.json \"main\", src/main.pooria, or legacy src/main.por)\n"
             "  --watch re-runs when the entry file changes\n"
             "  arguments after -- are passed to the program (System.args())\n");
      return 0;
    } else if (a[0] == '-' && a[1] != '\0') {
      fprintf(stderr, "por dev: unknown option '%s'\n", a);
      return 2;
    } else entry = a;
  }
  char err[512] = "";
  char *path = sdk_resolve_entry(entry, err, sizeof err);
  if (!path) {
    fprintf(stderr, "por dev: %s\n", err);
    return 1;
  }
  por_runtime_init();
  extern void por_set_args(int argc, char **argv);
  por_set_args(nrunargs, (char **)runargs);
  double mt = sdk_mtime(path);
  for (;;) {
    int code = sdk_run_file(path);
    if (!watch) {
      free(path);
      return code;
    }
    printf("por dev: watching %s (Ctrl-C to stop)\n", path);
    fflush(stdout);
    for (;;) {
      sdk_sleep_ms(1000);
      double now = sdk_mtime(path);
      if (now != mt) { mt = now; break; }
    }
    printf("\npor dev: change detected, rebuilding %s\n\n", path);
  }
  free(path);
  return 0;
}

/* ---- por serve (static files) ----------------------------------------------- */

int sdk_serve(int argc, char **argv) {
  const char *dir = ".";
  int port = 8080;
  const char *host = "127.0.0.1";
  for (int i = 0; i < argc; i++) {
    const char *a = argv[i];
    if (strcmp(a, "--port") == 0 || strcmp(a, "-p") == 0) {
      if (i + 1 >= argc) { fprintf(stderr, "por serve: --port needs a value\n"); return 2; }
      port = atoi(argv[++i]);
    } else if (strncmp(a, "--port=", 7) == 0) port = atoi(a + 7);
    else if (strcmp(a, "--host") == 0 && i + 1 < argc) host = argv[++i];
    else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
      printf("usage: por serve [dir] [--port N] [--host ADDR]\n"
             "  serves static files from dir (default .) over HTTP/1.1\n");
      return 0;
    } else if (a[0] == '-') {
      fprintf(stderr, "por serve: unknown option '%s'\n", a);
      return 2;
    } else dir = a;
  }
  if (port < 1 || port > 65535) {
    fprintf(stderr, "por serve: invalid port %d\n", port);
    return 2;
  }
  if (!fs_is_dir(dir)) {
    fprintf(stderr, "por serve: not a directory: %s\n", dir);
    return 1;
  }
  por_runtime_init();
  extern int por_sdk_serve_static(const char *host, int port, const char *dir);
  return por_sdk_serve_static(host, port, dir);
}

/* ---- por docs --------------------------------------------------------------- */

/* 1-based line of `pos` inside `src` (JSON docs carry declaration
 * positions for editor tooling: the API converts them to 0-based). */
static int docs_line_of(const char *src, const char *pos) {
  int n = 1;
  for (const char *q = src; q < pos && *q; q++)
    if (*q == '\n') n++;
  return n;
}

static int docs_one_file(const char *path, FILE *out, int as_json) {
  size_t len = 0;
  char *src = fs_read_file(path, &len);
  if (!src) {
    fprintf(stderr, "por docs: cannot read %s\n", path);
    return 1;
  }
  const char *base = strrchr(path, '/');
  base = base ? base + 1 : path;
  char modname[256];
  snprintf(modname, sizeof modname, "%s", base);
  char *dot = strrchr(modname, '.');
  if (dot) *dot = 0;

  if (as_json) fprintf(out, "{\n  \"module\": \"%s\",\n  \"source\": \"%s\",\n  \"items\": [\n", modname, path);
  else fprintf(out, "# `%s`\n\nSource: `%s`\n\n", modname, path);

  int first = 1;
  char doc[8192];
  size_t doclen = 0;
  doc[0] = 0;
  const char *p = src;
  while (*p) {
    const char *line = p;
    const char *nl = strchr(p, '\n');
    size_t llen = nl ? (size_t)(nl - p) : strlen(p);
    p = nl ? nl + 1 : p + llen;
    while (llen > 0 && (line[llen - 1] == '\r' || line[llen - 1] == ' ' || line[llen - 1] == '\t')) llen--;
    size_t i = 0;
    while (i < llen && (line[i] == ' ' || line[i] == '\t')) i++;
    if (i < llen && line[i] == '#') {
      size_t start = i + 1;
      if (start < llen && line[start] == ' ') start++;
      size_t clen = llen - start;
      if (doclen + clen + 2 < sizeof doc) {
        memcpy(doc + doclen, line + start, clen);
        doclen += clen;
        doc[doclen++] = '\n';
        doc[doclen] = 0;
      }
      continue;
    }
    const char *kind = NULL;
    if (llen > 9 && strncmp(line, "function ", 9) == 0) kind = "function";
    else if (llen > 5 && strncmp(line, "type ", 5) == 0) kind = "type";
    else if (llen > 7 && strncmp(line, "native ", 7) == 0) kind = "native";
    if (kind) {
      char sig[512];
      size_t sl = llen < sizeof sig - 1 ? llen : sizeof sig - 1;
      memcpy(sig, line, sl);
      sig[sl] = 0;
      const char *nstart = line + strlen(kind) + 1;
      char name[128];
      size_t ni = 0;
      while (nstart[ni] && (isalnum((unsigned char)nstart[ni]) || nstart[ni] == '_') &&
             ni + 1 < sizeof name) {
        name[ni] = nstart[ni];
        ni++;
      }
      name[ni] = 0;
      /* natives are implementation details unless they carry a doc comment */
      if (ni > 0 && (kind[0] != 'n' || doc[0] != 0)) {
        if (as_json) {
          if (!first) fprintf(out, ",\n");
          first = 0;
          fprintf(out, "    {\"kind\": \"%s\", \"name\": \"%s\", \"line\": %d, \"signature\": \"",
                  kind, name, docs_line_of(src, line));
          for (const char *x = sig; *x; x++) {
            if (*x == '"' || *x == '\\') fputc('\\', out);
            fputc(*x, out);
          }
          fprintf(out, "\", \"doc\": \"");
          for (const char *x = doc; *x; x++) {
            if (*x == '"' || *x == '\\') fputc('\\', out);
            else if (*x == '\n') { fputs("\\n", out); continue; }
            fputc(*x, out);
          }
          fprintf(out, "\"}");
        } else {
          fprintf(out, "### `%s`\n\n```pooria\n%s\n```\n\n", name, sig);
          if (doc[0]) fprintf(out, "%s\n", doc);
        }
      }
      doc[0] = 0;
      doclen = 0;
      continue;
    }
    if (llen > 0) {
      doc[0] = 0;
      doclen = 0;
    }
  }
  if (as_json) fprintf(out, "\n  ]\n}\n");
  free(src);
  return 0;
}

int sdk_docs(int argc, char **argv) {
  const char *outdir = NULL;
  int as_json = 0;
  Vec paths;
  vec_init(&paths);
  for (int i = 0; i < argc; i++) {
    const char *a = argv[i];
    if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
      printf("usage: por docs [paths...] [-o DIR] [--json]\n"
             "  extract doc comments (# lines above declarations)\n"
             "  no paths: lib/ and src/ (.pooria and legacy .por sources)\n");
      for (int j = 0; j < paths.len; j++) free(paths.items[j]);
      vec_free(&paths);
      return 0;
    } else if (strcmp(a, "--json") == 0) as_json = 1;
    else if (strcmp(a, "-o") == 0 && i + 1 < argc) outdir = argv[++i];
    else if (strncmp(a, "-o", 2) == 0 && a[2]) outdir = a + 2;
    else if (a[0] == '-') {
      fprintf(stderr, "por docs: unknown option '%s'\n", a);
      for (int j = 0; j < paths.len; j++) free(paths.items[j]);
      vec_free(&paths);
      return 2;
    } else vec_push(&paths, por_strdup(a));
  }
  if (paths.len == 0) {
    sdk_walk("lib", ".pooria", ".por", &paths);
    sdk_walk("src", ".pooria", ".por", &paths);
  }
  /* expand directories */
  Vec files;
  vec_init(&files);
  for (int i = 0; i < paths.len; i++) {
    const char *p = paths.items[i];
    if (fs_is_dir(p)) sdk_walk(p, ".pooria", ".por", &files);
    else if (fs_exists(p)) vec_push(&files, por_strdup(p));
    else {
      fprintf(stderr, "por docs: no such path '%s'\n", p);
      for (int j = 0; j < paths.len; j++) free(paths.items[j]);
      vec_free(&paths);
      for (int j = 0; j < files.len; j++) free(files.items[j]);
      vec_free(&files);
      return 2;
    }
  }
  for (int i = 0; i < paths.len; i++) free(paths.items[i]);
  vec_free(&paths);
  if (files.len == 0) {
    fprintf(stderr, "por docs: no source files found\n");
    vec_free(&files);
    return 1;
  }
  if (outdir) fs_mkdir_p(outdir);
  int rc = 0;
  for (int i = 0; i < files.len; i++) {
    const char *p = files.items[i];
    FILE *out = stdout;
    char outpath[1200] = "";
    if (outdir) {
      const char *base = strrchr(p, '/');
      base = base ? base + 1 : p;
      char stem[256];
      snprintf(stem, sizeof stem, "%s", base);
      char *dot = strrchr(stem, '.');
      if (dot) *dot = 0;
      snprintf(outpath, sizeof outpath, "%s/%s.%s", outdir, stem, as_json ? "json" : "md");
      out = fopen(outpath, "w");
      if (!out) {
        fprintf(stderr, "por docs: cannot write %s\n", outpath);
        rc = 1;
        continue;
      }
    }
    rc |= docs_one_file(p, out, as_json);
    if (outdir) {
      fclose(out);
      printf("wrote %s\n", outpath);
    }
  }
  for (int i = 0; i < files.len; i++) free(files.items[i]);
  vec_free(&files);
  return rc;
}

/* ---- por doctor ------------------------------------------------------------- */

static void doctor_line(const char *name, int ok, const char *detail) {
  printf("  [%s] %-22s %s\n", ok ? "ok" : "--", name, detail ? detail : "");
}

int sdk_doctor(int argc, char **argv) {
  (void)argv;
  if (argc > 0 && (strcmp(argv[0], "-h") == 0 || strcmp(argv[0], "--help") == 0)) {
    printf("usage: por doctor\n  checks the POORIA toolchain and environment\n");
    return 0;
  }
  int problems = 0;
  char buf[512];
  printf("POORIA doctor\n");
  snprintf(buf, sizeof buf, "pooria %s", POR_VERSION);
  doctor_line("compiler", 1, buf);
  char *root = pkg_project_root(NULL);
  if (root) {
    char *mp = fs_join(root, "pooria.json");
    Manifest m;
    char err[256] = "";
    if (fs_exists(mp) && manifest_load(mp, &m, err, sizeof err) == 0) {
      snprintf(buf, sizeof buf, "%s@%s (%s)", m.name ? m.name : "?", m.version ? m.version : "?", root);
      doctor_line("project", 1, buf);
      manifest_free(&m);
    } else {
      doctor_line("project", 0, err[0] ? err : "pooria.json is invalid");
      problems++;
    }
    free(mp);
    char *lkp = fs_join(root, "pooria.lock");
    if (fs_exists(lkp)) doctor_line("lockfile", 1, "pooria.lock present");
    else { doctor_line("lockfile", 0, "missing pooria.lock"); problems++; }
    free(lkp);
    free(root);
  } else {
    doctor_line("project", 1, "not inside a project (run 'por init' to create one)");
  }
  const char *home = getenv("HOME");
  doctor_line("HOME", home && *home, home ? home : "(unset)");
  const char *ph = getenv("POORIA_HOME");
  doctor_line("POORIA_HOME", 1, ph && *ph ? ph : "(using default)");
  por_runtime_init();
  struct { const char *label; const char *n1; const char *n2; } caps[] = {
    {"filesystem", "fs_stat", "fs_size"},
    {"database (sqlite)", "db_open", "db_query"},
#ifdef POR_EXT_POORIADB
    {"database (pooriadb)", "pdb_open", "pdb_query"},
#endif
    {"crypto (mbedtls)", "crypto_sha256", "crypto_aes_gcm_encrypt"},
    {"networking", "net_tcp_connect", "net_tcp_listen"},
    {"tls", "net_tls_connect", "net_tls_info"},
    {"web", "web_server", "web_http_request"},
    {"async", "async_spawn", "async_channel"},
    {"ui", "ui_new", "ui_snapshot"},
    {"system", "sys_exec", "sys_args"},
  };
  for (size_t i = 0; i < sizeof caps / sizeof caps[0]; i++) {
    int have = native_find(caps[i].n1) != NULL && native_find(caps[i].n2) != NULL;
    doctor_line(caps[i].label, have, have ? "available" : "not built into this binary");
    if (!have) problems++;
  }
  if (problems == 0) printf("\nall checks passed\n");
  else printf("\n%d check(s) need attention\n", problems);
  return problems == 0 ? 0 : 1;
}

/* ---- por db ----------------------------------------------------------------- */

#ifdef POR_EXT_SQLITE
#include "../ext/db_backend.h"
#endif

#ifdef POR_EXT_SQLITE
static void print_sql_rows(const DbBackend *be, DbStmt *st) {
  int ncol = be->column_count(st);
  int row = 0;
  for (;;) {
    char err[256] = "";
    int rc = be->step(st, err, sizeof err);
    if (rc != 1) {
      if (rc < 0) fprintf(stderr, "por db: %s\n", err);
      break;
    }
    if (row == 0) {
      for (int i = 0; i < ncol; i++) {
        if (i) fputc('\t', stdout);
        fputs(be->column_name(st, i), stdout);
      }
      fputc('\n', stdout);
    }
    for (int i = 0; i < ncol; i++) {
      DbCell c;
      memset(&c, 0, sizeof c);
      if (i) fputc('\t', stdout);
      if (be->column(st, i, &c) == 0) {
        if (c.type == DB_INT) printf("%lld", (long long)c.i);
        else if (c.type == DB_FLOAT) printf("%g", c.d);
        else if (c.type == DB_TEXT) fwrite(c.text, 1, (size_t)c.text_len, stdout);
        else if (c.type == DB_BLOB) printf("<blob %d bytes>", c.blob_len);
        else printf("NULL");
      }
    }
    fputc('\n', stdout);
    row++;
  }
}
#endif

int sdk_db(int argc, char **argv) {
#ifdef POR_EXT_SQLITE
  if (argc < 1 || strcmp(argv[0], "-h") == 0 || strcmp(argv[0], "--help") == 0) {
    printf("usage: por db <command> [args]\n"
           "  create <file.db>                         create/initialise a SQLite database\n"
           "  status <file.db>                         tables, row counts and migration version\n"
           "  tables <file.db>                         list tables\n"
           "  query <file.db> <sql>                    run a query and print rows (TSV)\n"
           "  exec <file.db> <sql>                     run a statement (changes/last id)\n"
           "  migrate <file.db> <migrations.sql>       apply migrations marked '-- @migration <version> <name>'\n");
    return argc < 1 ? 2 : 0;
  }
  const DbBackend *be = db_backend_sqlite();
  if (!be) {
    fprintf(stderr, "por db: sqlite backend not available\n");
    return 1;
  }
  const char *cmd = argv[0];
  if (strcmp(cmd, "create") == 0) {
    if (argc < 2) { fprintf(stderr, "por db create: missing database path\n"); return 2; }
    DbConn *c = NULL;
    char err[256] = "";
    if (be->open(&c, argv[1], err, sizeof err) != 0) {
      fprintf(stderr, "por db create: %s\n", err);
      return 1;
    }
    int64_t ch = 0, lid = 0;
    be->exec(c, "CREATE TABLE IF NOT EXISTS _pooria_migrations (version INTEGER PRIMARY KEY, name TEXT NOT NULL, applied_ms INTEGER NOT NULL)", NULL, 0, &ch, &lid, err, sizeof err);
    be->close(c);
    printf("created %s\n", argv[1]);
    return 0;
  }
  if (strcmp(cmd, "tables") == 0) {
    if (argc < 2) { fprintf(stderr, "por db tables: missing database path\n"); return 2; }
    DbConn *c = NULL;
    char err[256] = "";
    if (be->open(&c, argv[1], err, sizeof err) != 0) { fprintf(stderr, "por db: %s\n", err); return 1; }
    DbStmt *st = NULL;
    if (be->prepare(c, "SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' ORDER BY name", &st, err, sizeof err) != 0) {
      fprintf(stderr, "por db: %s\n", err);
      be->close(c);
      return 1;
    }
    print_sql_rows(be, st);
    be->finalize(st);
    be->close(c);
    return 0;
  }
  if (strcmp(cmd, "status") == 0) {
    if (argc < 2) { fprintf(stderr, "por db status: missing database path\n"); return 2; }
    DbConn *c = NULL;
    char err[256] = "";
    if (be->open(&c, argv[1], err, sizeof err) != 0) { fprintf(stderr, "por db: %s\n", err); return 1; }
    printf("database: %s\n", argv[1]);
    DbStmt *st = NULL;
    int ntab = 0;
    if (be->prepare(c, "SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' ORDER BY name", &st, err, sizeof err) == 0) {
      printf("tables:\n");
      while (be->step(st, err, sizeof err) == 1) {
        DbCell cell;
        memset(&cell, 0, sizeof cell);
        be->column(st, 0, &cell);
        char namebuf[256];
        int cl = cell.text_len < 255 ? cell.text_len : 255;
        if (cl < 0) cl = 0;
        memcpy(namebuf, cell.text ? cell.text : "", (size_t)cl);
        namebuf[cl] = 0;
        char q[512];
        snprintf(q, sizeof q, "SELECT COUNT(*) FROM \"%s\"", namebuf);
        DbStmt *cs = NULL;
        int64_t count = -1;
        if (be->prepare(c, q, &cs, err, sizeof err) == 0) {
          if (be->step(cs, err, sizeof err) == 1) {
            DbCell cc;
            memset(&cc, 0, sizeof cc);
            be->column(cs, 0, &cc);
            count = cc.i;
          }
          be->finalize(cs);
        }
        printf("  %-24s %lld rows\n", namebuf, (long long)count);
        ntab++;
      }
      be->finalize(st);
    }
    printf("tables: %d\n", ntab);
    if (be->prepare(c, "SELECT COALESCE(MAX(version), 0) FROM _pooria_migrations", &st, err, sizeof err) == 0) {
      if (be->step(st, err, sizeof err) == 1) {
        DbCell cell;
        memset(&cell, 0, sizeof cell);
        be->column(st, 0, &cell);
        printf("migration version: %lld\n", (long long)cell.i);
      }
      be->finalize(st);
    } else {
      printf("migration version: 0 (no migration table)\n");
    }
    be->close(c);
    return 0;
  }
  if (strcmp(cmd, "query") == 0) {
    if (argc < 3) { fprintf(stderr, "por db query: missing database path or sql\n"); return 2; }
    DbConn *c = NULL;
    char err[256] = "";
    if (be->open(&c, argv[1], err, sizeof err) != 0) { fprintf(stderr, "por db: %s\n", err); return 1; }
    DbStmt *st = NULL;
    if (be->prepare(c, argv[2], &st, err, sizeof err) != 0) {
      fprintf(stderr, "por db query: %s\n", err);
      be->close(c);
      return 1;
    }
    print_sql_rows(be, st);
    be->finalize(st);
    be->close(c);
    return 0;
  }
  if (strcmp(cmd, "exec") == 0) {
    if (argc < 3) { fprintf(stderr, "por db exec: missing database path or sql\n"); return 2; }
    DbConn *c = NULL;
    char err[256] = "";
    if (be->open(&c, argv[1], err, sizeof err) != 0) { fprintf(stderr, "por db: %s\n", err); return 1; }
    int64_t ch = 0, lid = 0;
    if (be->exec(c, argv[2], NULL, 0, &ch, &lid, err, sizeof err) != 0) {
      fprintf(stderr, "por db exec: %s\n", err);
      be->close(c);
      return 1;
    }
    printf("changes=%lld last_id=%lld\n", (long long)ch, (long long)lid);
    be->close(c);
    return 0;
  }
  if (strcmp(cmd, "migrate") == 0) {
    if (argc < 3) { fprintf(stderr, "por db migrate: usage: por db migrate <db> <migrations.sql>\n"); return 2; }
    size_t len = 0;
    char *sql = fs_read_file(argv[2], &len);
    if (!sql) { fprintf(stderr, "por db migrate: cannot read %s\n", argv[2]); return 1; }
    DbConn *c = NULL;
    char err[256] = "";
    if (be->open(&c, argv[1], err, sizeof err) != 0) { fprintf(stderr, "por db: %s\n", err); free(sql); return 1; }
    int64_t ch = 0, lid = 0;
    be->exec(c, "CREATE TABLE IF NOT EXISTS _pooria_migrations (version INTEGER PRIMARY KEY, name TEXT NOT NULL, applied_ms INTEGER NOT NULL)", NULL, 0, &ch, &lid, err, sizeof err);
    int applied = 0;
    const char *p = sql;
    int saw_marker = 0;
    while (*p) {
      const char *mark = strstr(p, "-- @migration ");
      if (!mark) break;
      saw_marker = 1;
      mark += strlen("-- @migration ");
      int ver = atoi(mark);
      const char *nameStart = mark;
      while (*nameStart && *nameStart != ' ' && *nameStart != '\n' && *nameStart != '\r') nameStart++;
      while (*nameStart == ' ') nameStart++;
      const char *nameEnd = nameStart;
      while (*nameEnd && *nameEnd != '\n' && *nameEnd != '\r') nameEnd++;
      char name[128];
      size_t nl = (size_t)(nameEnd - nameStart);
      if (nl > 127) nl = 127;
      memcpy(name, nameStart, nl);
      name[nl] = 0;
      const char *body = nameEnd;
      while (*body == '\r' || *body == '\n') body++;
      const char *next = strstr(body, "-- @migration ");
      size_t blen = next ? (size_t)(next - body) : strlen(body);
      char *bsql = por_alloc(blen + 1);
      memcpy(bsql, body, blen);
      bsql[blen] = 0;
      char q[256];
      snprintf(q, sizeof q, "SELECT 1 FROM _pooria_migrations WHERE version = %d", ver);
      DbStmt *st = NULL;
      int exists = 0;
      if (be->prepare(c, q, &st, err, sizeof err) == 0) {
        if (be->step(st, err, sizeof err) == 1) exists = 1;
        be->finalize(st);
      }
      if (!exists) {
        if (be->exec(c, "BEGIN", NULL, 0, &ch, &lid, err, sizeof err) != 0) {
          fprintf(stderr, "por db migrate: %s\n", err);
          free(bsql); be->close(c); free(sql);
          return 1;
        }
        if (be->exec(c, bsql, NULL, 0, &ch, &lid, err, sizeof err) != 0) {
          fprintf(stderr, "por db migrate: migration %d (%s): %s\n", ver, name, err);
          be->exec(c, "ROLLBACK", NULL, 0, &ch, &lid, err, sizeof err);
          free(bsql); be->close(c); free(sql);
          return 1;
        }
        char ins[512];
        snprintf(ins, sizeof ins,
                 "INSERT INTO _pooria_migrations (version, name, applied_ms) VALUES (%d, '%s', 0)",
                 ver, name);
        be->exec(c, ins, NULL, 0, &ch, &lid, err, sizeof err);
        be->exec(c, "COMMIT", NULL, 0, &ch, &lid, err, sizeof err);
        printf("applied migration %d (%s)\n", ver, name);
        applied++;
      }
      free(bsql);
      if (!next) break;
      p = next;
    }
    if (!saw_marker && len > 0) {
      /* treat a plain .sql file as one migration v1 */
      if (be->exec(c, sql, NULL, 0, &ch, &lid, err, sizeof err) != 0) {
        fprintf(stderr, "por db migrate: %s\n", err);
        be->close(c);
        free(sql);
        return 1;
      }
      char ins[256];
      snprintf(ins, sizeof ins,
               "INSERT OR IGNORE INTO _pooria_migrations (version, name, applied_ms) VALUES (1, '%s', 0)",
               argv[2]);
      be->exec(c, ins, NULL, 0, &ch, &lid, err, sizeof err);
      applied = 1;
    }
    printf("%d migration(s) applied\n", applied);
    be->close(c);
    free(sql);
    return 0;
  }
  fprintf(stderr, "por db: unknown command '%s'\n", cmd);
  return 2;
#else
  (void)argc; (void)argv;
  fprintf(stderr, "por db: this build has no SQLite backend (POR_SQLITE=0)\n");
  return 1;
#endif
}

/* ---- por lint --------------------------------------------------------------- */

static void lint_file(const char *path, int *issues) {
  size_t len = 0;
  char *src = fs_read_file(path, &len);
  if (!src) return;
  int line = 1;
  const char *p = src;
  while (*p) {
    const char *nl = strchr(p, '\n');
    size_t llen = nl ? (size_t)(nl - p) : strlen(p);
    if (llen > 0 && (p[llen - 1] == ' ' || p[llen - 1] == '\t')) {
      printf("%s:%d: warning: trailing whitespace\n", path, line);
      (*issues)++;
    }
    for (size_t i = 0; i < llen; i++) {
      if (p[i] == '\t') {
        printf("%s:%d: warning: tab character\n", path, line);
        (*issues)++;
        break;
      }
    }
    if (llen > 120) {
      printf("%s:%d: warning: line is %zu characters (limit 120)\n", path, line, llen);
      (*issues)++;
    }
    p = nl ? nl + 1 : p + llen;
    line++;
  }
  free(src);
}

int sdk_lint(int argc, char **argv) {
  Vec paths;
  vec_init(&paths);
  for (int i = 0; i < argc; i++) {
    if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
      printf("usage: por lint [paths...]\n  static style checks over .pooria and legacy .por sources (default: lib/ src/)\n");
      for (int j = 0; j < paths.len; j++) free(paths.items[j]);
      vec_free(&paths);
      return 0;
    }
    vec_push(&paths, por_strdup(argv[i]));
  }
  Vec files;
  vec_init(&files);
  if (paths.len == 0) {
    sdk_walk("lib", ".pooria", ".por", &files);
    sdk_walk("src", ".pooria", ".por", &files);
  } else {
    for (int i = 0; i < paths.len; i++) {
      const char *p = paths.items[i];
      if (fs_is_dir(p)) sdk_walk(p, ".pooria", ".por", &files);
      else if (fs_exists(p)) vec_push(&files, por_strdup(p));
      else {
        fprintf(stderr, "por lint: no such path '%s'\n", p);
        for (int j = 0; j < paths.len; j++) free(paths.items[j]);
        vec_free(&paths);
        for (int j = 0; j < files.len; j++) free(files.items[j]);
        vec_free(&files);
        return 2;
      }
    }
  }
  for (int i = 0; i < paths.len; i++) free(paths.items[i]);
  vec_free(&paths);
  int issues = 0;
  for (int i = 0; i < files.len; i++) {
    lint_file(files.items[i], &issues);
    free(files.items[i]);
  }
  vec_free(&files);
  if (issues == 0) printf("lint: no issues found\n");
  return issues == 0 ? 0 : 1;
}

/* ---- por clean -------------------------------------------------------------- */

int sdk_clean(int argc, char **argv) {
  int dist = 0;
  for (int i = 0; i < argc; i++) {
    if (strcmp(argv[i], "--dist") == 0) dist = 1;
    else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
      printf("usage: por clean [--dist]\n"
             "  removes build artifacts (build/, out/, *.pbc); --dist also removes dist/\n");
      return 0;
    } else {
      fprintf(stderr, "por clean: unknown option '%s'\n", argv[i]);
      return 2;
    }
  }
  char *root = pkg_project_root(NULL);
  const char *base = root ? root : ".";
  int removed = 0;
  const char *dirs[] = {"build", "out"};
  for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
    char *p = fs_join(base, dirs[i]);
    if (fs_is_dir(p)) {
      fs_rm_rf(p);
      printf("removed %s\n", p);
      removed++;
    }
    free(p);
  }
  if (dist) {
    char *p = fs_join(base, "dist");
    if (fs_is_dir(p)) {
      fs_rm_rf(p);
      printf("removed %s\n", p);
      removed++;
    }
    free(p);
  }
  Vec pbc;
  vec_init(&pbc);
  sdk_walk(base, ".pbc", NULL, &pbc);
  for (int i = 0; i < pbc.len; i++) {
    fs_remove_file(pbc.items[i]);
    printf("removed %s\n", (char *)pbc.items[i]);
    removed++;
    free(pbc.items[i]);
  }
  vec_free(&pbc);
  if (removed == 0) printf("nothing to clean\n");
  free(root);
  return 0;
}
