/* POORIA fuzz targets.
 *
 * One entry point, eight targets: lexer, parser, sema, pbc (bytecode
 * verifier/deserializer), json, zip, zipextract (sandboxed extraction to
 * disk), manifest.  See fuzz/README.md for
 * how to build, run, and reproduce findings.  No coverage is claimed:
 * these are bounded smoke/differential harnesses, not coverage-guided
 * proof.
 */
#ifndef POR_FUZZ_TARGETS_H
#define POR_FUZZ_TARGETS_H

#include <stddef.h>
#include <stdint.h>

/* Hard cap applied to every input before it reaches a target, so a single
 * iteration is bounded in time and memory. */
#define FUZZ_MAX_INPUT 8192

/* Runs `data` through the named target.  Returns 0 (the target's own
 * error handling reports rejects internally; a crash/hang is the failure
 * mode these harnesses exist to catch). */
int fuzz_execute(const char *target, const uint8_t *data, size_t size);

#endif
