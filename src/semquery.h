#ifndef POR_SEMQUERY_H
#define POR_SEMQUERY_H
/* Semantic queries over an analyzed CompileSession: the engine behind
 * the API's completion/hover/definition/references/rename/symbols
 * endpoints. Answers come from the AST + sema annotations (scopes,
 * bindings, inferred types, resolved signatures) — never from text
 * search.
 *
 * All coordinates in this API are 0-based (LSP convention); the walker
 * converts the compiler's 1-based positions on output.
 *
 * The session must have been populated with cs_analyze_string() (and/or
 * normal compilation) so that ModuleInfo.program ASTs are available.
 */

#include "compile.h"

/* uri <-> path mapping for output: analyses identify files by the path
 * key they were compiled under; queries report client-facing uris. */
typedef struct {
  const char *path; /* ModuleInfo.path / source name */
  const char *uri;  /* client uri for that path */
} SemqUriMap;

/* Run one query. Returns malloc'd JSON (never NULL), shape:
 *   { "op": "...", "engine": "sema"|"parse", "payload": {...} }
 * op: "model" | "completion" | "hover" | "definition" |
 *     "references" | "rename"
 * line/col: 0-based cursor; prefix: completion identifier prefix
 * (server-extracted); new_name: rename target.
 * The caller wraps the result in the native envelope. */
char *semq_query(CompileSession *cs, const char *op,
                 const SemqUriMap *urimap, int nurimap,
                 const char *entry_path,
                 int line, int col,
                 const char *prefix, const char *new_name);

/* Release a string returned by semq_query(). */
void semq_free(char *json);

#endif
