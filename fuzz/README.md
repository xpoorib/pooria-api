# POORIA fuzzing

Bounded, reproducible fuzz harnesses for the untrusted-input surfaces of
the compiler and runtime. **This is a smoke/differential suite, not a
coverage claim**: no line/branch coverage is measured or reported here,
and none should be inferred from the existence of these targets.

## Targets

| target     | exercises                                            | input          |
|------------|------------------------------------------------------|----------------|
| `lexer`    | tokenizer until EOF/error                            | source text    |
| `parser`   | AST construction (no semantics)                      | source text    |
| `sema`     | full front end via `cs_compile_string`               | source text    |
| `pbc`      | `.pbc` deserializer + bytecode verifier              | binary         |
| `json`     | raw JSON parser                                      | text           |
| `zip`      | zip central-directory/entry parsing + `zip_path_safe`| binary         |
| `zipextract` | `zip_extract()` to disk, sandboxed under `$TMPDIR/pooria-fuzzzip-<pid>/…` (removed after every input) | binary |
| `manifest` | `pooria.json` parse + validation                     | text           |

All inputs are capped at `FUZZ_MAX_INPUT` (8 KiB). Each driver iteration
has a 2 s alarm (a hang is a finding) and the standalone driver bounds
its address space with `setrlimit` (skipped under ASan, which reserves
its own shadow mapping).

**Extraction-to-disk (`zipextract`):** `zip_extract` is exercised to disk,
but inside a disposable sandbox directory created two levels under `TMPDIR`
(`$TMPDIR/pooria-fuzzzip-<pid>/s/a/x`) that is emptied after every input
and removed at process exit. A traversal bug would still land inside that
sandbox root rather than the repository, and the harness only claims to
catch crashes, hangs and sanitizer findings — it does **not** prove a
hostile archive cannot write outside `dest_dir` on every platform. The
deterministic hostile-archive battery in `tests/pkg.c`
(`test_zip_hostile`: zip-slip, absolute path, drive letter, backslash,
embedded NUL, truncated/corrupt central directory, duplicate entries,
symlink entries) is the regression gate for that property; the fuzz target
is coverage of the same code path, not a proof.

## Running

```sh
make fuzz-smoke        # standalone gcc driver, all 8 targets, ~seconds
make fuzz-smoke-asan   # same under -fsanitize=address,undefined
bash fuzz/libfuzzer.sh # Clang libFuzzer + ASan/UBSan (CI job "fuzz")
```

`make test` runs `fuzz-smoke` on POSIX platforms (the harness uses
POSIX APIs and is skipped on Windows; Windows CI still exercises these
parsers through the regular suites).

## Reproducing a finding

The driver is deterministic: the same `--seed` replays the same input
sequence, and the input about to run is written to `fuzz/.current`
before each iteration. `fuzz/smoke.sh` copies it to `fuzz/crashes/` on
failure and prints the exact command:

```sh
./fuzz/pfuzz pbc --seed 20261213 --iters 3000 --corpus fuzz/corpus/pbc
```

libFuzzer artifacts are written by `-artifact_prefix` into
`fuzz/crashes/`.

## Turning a crash into a regression

1. Save the artifact under `fuzz/crashes/` with a descriptive name.
2. Add a deterministic regression test: a `.pooria`/`.pbc`/`.json` case in
   `tests/unit.c` (`expect_pbc_reject` for bytecode) or a case in
   `tests/integration.sh` for source-level inputs.
3. Fix the underlying defect — never silence the harness, never weaken
   the verifier to make an input pass.
4. Re-run `make fuzz-smoke` and `make test-asan`.

## Seed corpus

`fuzz/corpus/` holds small, valid inputs per target (source snippets, a
compiled `.pbc`, JSON/manifest samples, zips — including one with a
`../` path that `zip_path_safe` must reject). The corpus is committed so
runs are reproducible from a fresh clone.
