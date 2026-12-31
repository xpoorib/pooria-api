/* The `por` command-line compiler and runner. */

#include "cmd_test.h"
#include "fmt.h"
#include "compile.h"
#include "cmd_pkg.h"
#include "sdk.h"
#include "vm.h"

extern void por_runtime_init(void);
extern void por_set_args(int argc, char **argv);
#include <errno.h>
#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#endif

void repl_run(void); /* repl.c */

static void print_diags(CompileSession *cs) {
  diags_print(&cs->errs, stderr);
}

static int cmd_run(const char *path) {
  CompileSession cs;
  cs_init(&cs);
  char *err = NULL;
  Image *im = cs_compile_file(&cs, path, &err);
  if (!im) {
    print_diags(&cs);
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

static int cmd_build(const char *path, const char *out_path) {
  CompileSession cs;
  cs_init(&cs);
  char *err = NULL;
  Image *im = cs_compile_file(&cs, path, &err);
  if (!im) {
    print_diags(&cs);
    if (cs.errs.len == 0) fprintf(stderr, "pooria: %s\n", err ? err : "compile failed");
    free(err);
    cs_free(&cs);
    return 1;
  }
  free(err);
  size_t len = 0;
  uint8_t *buf = pbc_serialize(im, &len);
  FILE *f = fopen(out_path, "wb");
  if (!f) {
    fprintf(stderr, "pooria: cannot write '%s': %s\n", out_path, strerror(errno));
    free(buf);
    cs_free(&cs);
    return 1;
  }
  if (fwrite(buf, 1, len, f) != len) {
    fprintf(stderr, "pooria: short write to '%s'\n", out_path);
    fclose(f);
    free(buf);
    cs_free(&cs);
    return 1;
  }
  fclose(f);
  free(buf);
  printf("wrote %s (%zu bytes)\n", out_path, len);
  cs_free(&cs);
  return 0;
}

static int cmd_check(const char *path) {
  CompileSession cs;
  cs_init(&cs);
  char *err = NULL;
  Image *im = cs_compile_file(&cs, path, &err);
  if (!im) {
    print_diags(&cs);
    if (cs.errs.len == 0) fprintf(stderr, "pooria: %s\n", err ? err : "check failed");
    free(err);
    cs_free(&cs);
    return 1;
  }
  free(err);
  printf("%s: OK (%d module(s), %d proto(s))\n", path, cs.img.n_modules, cs.img.n_protos);
  cs_free(&cs);
  return 0;
}

static int cmd_dis(const char *path) {
  size_t n = strlen(path);
  if (n > 4 && strcmp(path + n - 4, ".pbc") == 0) {
    FILE *f = fopen(path, "rb");
    if (!f) {
      fprintf(stderr, "pooria: cannot read '%s'\n", path);
      return 1;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = por_alloc((size_t)sz);
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
      fprintf(stderr, "pooria: read error\n");
      fclose(f);
      free(buf);
      return 1;
    }
    fclose(f);
    char *err = NULL;
    Image *im = pbc_load(buf, (size_t)sz, &err);
    free(buf);
    if (!im) {
      fprintf(stderr, "pooria: %s\n", err ? err : "load failed");
      free(err);
      return 1;
    }
    disasm_image(im, stdout);
    image_free(im);
    free(im);
    return 0;
  }
  CompileSession cs;
  cs_init(&cs);
  char *err = NULL;
  Image *im = cs_compile_file(&cs, path, &err);
  if (!im) {
    print_diags(&cs);
    if (cs.errs.len == 0) fprintf(stderr, "pooria: %s\n", err ? err : "compile failed");
    free(err);
    cs_free(&cs);
    return 1;
  }
  free(err);
  disasm_image(im, stdout);
  cs_free(&cs);
  return 0;
}

static int cmd_run_pbc(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) {
    fprintf(stderr, "pooria: cannot read '%s'\n", path);
    return 1;
  }
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t *buf = por_alloc((size_t)sz);
  if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
    fprintf(stderr, "pooria: read error\n");
    fclose(f);
    free(buf);
    return 1;
  }
  fclose(f);
  char *err = NULL;
  Image *im = pbc_load(buf, (size_t)sz, &err);
  free(buf);
  if (!im) {
    fprintf(stderr, "pooria: %s\n", err ? err : "load failed");
    free(err);
    return 1;
  }
  VM *vm = vm_create(im, &err);
  if (!vm) {
    fprintf(stderr, "pooria: %s\n", err ? err : "vm init failed");
    free(err);
    image_free(im);
    free(im);
    return 1;
  }
  free(err);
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
  image_free(im);
  free(im);
  return code;
}

static void usage(FILE *out) {
  fprintf(out,
    "pooria %s - the POORIA programming language\n"
    "\n"
    "usage:\n"
    "  por run <file.pooria>       compile and execute a program\n"
    "  por run <file.pbc>       execute compiled bytecode\n"
    "  por build <file.pooria> [-o out.pbc]\n"
    "                           compile to a .pbc bytecode file\n"
    "  por check <file.pooria>     parse, analyze and verify without running\n"
    "  por test [paths...]      run *_test.pooria or *_test.por programs\n"
    "  por fmt [--check] <path> format source in place (comments kept)\n"
    "  por dis <file>           disassemble .pooria, legacy .por, or .pbc\n"
    "  por repl                 start the interactive REPL\n"
    "  por <file.pooria>        shorthand for 'por run'\n"
    "  por version              print the version\n"
    "  source files: .pooria (current) and .por (legacy compatibility)\n"
    "\n"
    "package manager:\n"
    "  por init [directory]     create a new project\n"
    "  por install [name[@ver]] add/sync dependencies\n"
    "  por add <name[@ver]>     install and add to pooria.json (alias)\n"
    "  por remove <name>        drop a dependency\n"
    "  por update [name]        update within declared ranges\n"
    "  por list                 list installed packages\n"
    "  por search <query>       search the registry\n"
    "  por info <name>          registry details for a package\n"
    "  por verify               check installed package integrity\n"
    "  por publish [--upload]   pack a release (upload needs 'gh')\n"
    "  por validate [paths...]  validate manifests/lock/registry files\n"
    "\n"
    "sdk:\n"
    "  por dev [entry] [--watch] run the project entry and rebuild on change\n"
    "  por serve [dir] [--port N] serve static files over HTTP/1.1\n"
    "  por docs [paths...] [-o DIR] [--json] generate API documentation\n"
    "  por doctor               check toolchain and extension capabilities\n"
    "  por db <create|status|tables|query|exec|migrate> ...  SQLite CLI\n"
    "  por lint [paths...]      static style checks\n"
    "  por clean [--dist]       remove build artifacts\n",
    POR_VERSION);
}

int main(int argc, char **argv) {
#ifdef _WIN32
  /* Deterministic LF output for pipes and files (tests, tooling, logs).
   * A real console keeps the CRT text mode so interactive output gets
   * proper CRLF rendering. stdin stays in text mode so CRLF line endings
   * are normalized on input. */
  if (!_isatty(_fileno(stdout))) _setmode(_fileno(stdout), _O_BINARY);
  if (!_isatty(_fileno(stderr))) _setmode(_fileno(stderr), _O_BINARY);
#endif
  por_runtime_init();
  if (argc < 2) {
    repl_run();
    return 0;
  }
  const char *cmd = argv[1];
  if (strcmp(cmd, "version") == 0 || strcmp(cmd, "--version") == 0 ||
      strcmp(cmd, "-v") == 0) {
    printf("pooria %s\n", POR_VERSION);
    return 0;
  }
  if (strcmp(cmd, "help") == 0 || strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0) {
    usage(stdout);
    return 0;
  }
  if (strcmp(cmd, "repl") == 0) {
    repl_run();
    return 0;
  }
  if (strcmp(cmd, "run") == 0) {
    if (argc < 3) { fprintf(stderr, "por run: missing file\n"); return 2; }
    por_set_args(argc - 2, argv + 2);
    size_t n = strlen(argv[2]);
    if (n > 4 && strcmp(argv[2] + n - 4, ".pbc") == 0) return cmd_run_pbc(argv[2]);
    return cmd_run(argv[2]);
  }
  if (strcmp(cmd, "build") == 0) {
    if (argc < 3) { fprintf(stderr, "por build: missing file\n"); return 2; }
    const char *out = NULL;
    for (int i = 3; i < argc - 1; i++)
      if (strcmp(argv[i], "-o") == 0) out = argv[i + 1];
    char buf[4096];
    if (!out) {
      snprintf(buf, sizeof buf, "%s", argv[2]);
      char *dot = strrchr(buf, '.');
      if (dot && (strcmp(dot, ".pooria") == 0 || strcmp(dot, ".por") == 0))
        strcpy(dot, ".pbc");
      else strncat(buf, ".pbc", sizeof buf - strlen(buf) - 1);
      out = buf;
    }
    return cmd_build(argv[2], out);
  }
  if (strcmp(cmd, "check") == 0) {
    if (argc < 3) { fprintf(stderr, "por check: missing file\n"); return 2; }
    return cmd_check(argv[2]);
  }
  if (strcmp(cmd, "dis") == 0) {
    if (argc < 3) { fprintf(stderr, "por dis: missing file\n"); return 2; }
    return cmd_dis(argv[2]);
  }
  if (strcmp(cmd, "init") == 0) return cmd_init(argc - 2, argv + 2);
  if (strcmp(cmd, "install") == 0) return cmd_install(argc - 2, argv + 2);
  if (strcmp(cmd, "remove") == 0) return cmd_remove(argc - 2, argv + 2);
  if (strcmp(cmd, "update") == 0) return cmd_update(argc - 2, argv + 2);
  if (strcmp(cmd, "list") == 0) return cmd_list(argc - 2, argv + 2);
  if (strcmp(cmd, "search") == 0) return cmd_search(argc - 2, argv + 2);
  if (strcmp(cmd, "info") == 0) return cmd_info(argc - 2, argv + 2);
  if (strcmp(cmd, "verify") == 0) return cmd_verify(argc - 2, argv + 2);
  if (strcmp(cmd, "publish") == 0) return cmd_publish(argc - 2, argv + 2);
  if (strcmp(cmd, "validate") == 0) return cmd_validate(argc - 2, argv + 2);
  if (strcmp(cmd, "test") == 0) return cmd_test(argc - 2, argv + 2);
  if (strcmp(cmd, "fmt") == 0) {
    int check = 0;
    int nopts = 0;
    char **fargv = argv + 2; /* skip "<exe> fmt" */
    int fargc = argc - 2;
    for (int i = 0; i < fargc; i++) {
      if (strcmp(fargv[i], "--check") == 0) check = 1;
      else if (strcmp(fargv[i], "--help") == 0 || strcmp(fargv[i], "-h") == 0) {
        printf("usage: por fmt [--check] <file|dir>...\n"
               "  Formats POORIA source in place (or, with --check, only\n"
               "  lists files that are not canonically formatted).\n"
               "  Comments are preserved. Exit codes: 0 ok, 1 changes\n"
               "  needed (--check), 2 syntax or IO errors.\n");
        return 0;
      } else if (fargv[i][0] == '-' && fargv[i][1]) {
        fprintf(stderr, "pooria fmt: unknown option '%s'\n", fargv[i]);
        return 2;
      } else {
        fargv[nopts++] = fargv[i];
      }
    }
    if (nopts == 0) {
      fprintf(stderr, "usage: por fmt [--check] <file|dir>...\n");
      return 2;
    }
    return por_fmt_main(fargv, nopts, check);
  }
  if (strcmp(cmd, "dev") == 0) return sdk_dev(argc - 2, argv + 2);
  if (strcmp(cmd, "serve") == 0) return sdk_serve(argc - 2, argv + 2);
  if (strcmp(cmd, "docs") == 0 || strcmp(cmd, "doc") == 0) return sdk_docs(argc - 2, argv + 2);
  if (strcmp(cmd, "doctor") == 0) return sdk_doctor(argc - 2, argv + 2);
  if (strcmp(cmd, "db") == 0) return sdk_db(argc - 2, argv + 2);
  if (strcmp(cmd, "lint") == 0) return sdk_lint(argc - 2, argv + 2);
  if (strcmp(cmd, "clean") == 0) return sdk_clean(argc - 2, argv + 2);
  if (strcmp(cmd, "add") == 0) return cmd_install(argc - 2, argv + 2);
  if (strcmp(cmd, "pkg") == 0 || strcmp(cmd, "dbg") == 0 || strcmp(cmd, "lsp") == 0) {
    fprintf(stderr, "por %s: not available in this release (see ROADMAP.md)\n", cmd);
    return 2;
  }
  /* shorthand: por file.pooria */
  if (argc == 2) {
    size_t n = strlen(cmd);
    if (n > 4 && strcmp(cmd + n - 4, ".pbc") == 0) return cmd_run_pbc(cmd);
    return cmd_run(cmd);
  }
  fprintf(stderr, "por: unknown command '%s'\n", cmd);
  usage(stderr);
  return 2;
}
