#ifndef POR_SDK_H
#define POR_SDK_H
#include <stddef.h>
/* POORIA SDK subcommands: project-aware dev/build/run/check/test,
 * documentation generation, environment doctor, static dev server, and
 * the database CLI (create / migrate / status).
 *
 * Every command takes the arguments AFTER the command word (argc == 0
 * when there are none) and returns the process exit code:
 *   0 success, 1 failure, 2 usage error. */

int sdk_dev(int argc, char **argv);      /* por dev [entry] [--port N] ... */
int sdk_build(int argc, char **argv);    /* por build [entry|-p] [-o out] [--release] */
int sdk_docs(int argc, char **argv);     /* por docs [paths...] [-o outdir] */
int sdk_doctor(int argc, char **argv);   /* por doctor */
int sdk_serve(int argc, char **argv);    /* por serve [dir] [--port N] */
int sdk_db(int argc, char **argv);       /* por db create|migrate|status|query ... */
int sdk_add(int argc, char **argv);      /* alias of install with manifest update */
int sdk_clean(int argc, char **argv);    /* remove build outputs (.pbc, dist) */
int sdk_lint(int argc, char **argv);     /* static source checks */

/* Resolve the entry file for the current project: explicit path, else the
 * manifest `main`, else src/main.pooria / src/main.por / main.pooria / main.por.
 * Returns a malloc'd path or NULL (writes a message into err). */
char *sdk_resolve_entry(const char *explicit_path, char *err, size_t errsz);

/* Recognised source extensions for project entry points. */
int sdk_is_possible_entry(const char *name);

#endif
