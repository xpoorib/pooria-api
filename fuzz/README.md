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
| `manifest` | `pooria.json` parse + validation                     | text           |

All inputs are capped at `FUZZ_MAX_INPUT` (8 KiB). Each driver iteration
has a 2 s alarm (a hang is a finding) and the standalone driver bounds
its address space with `setrlimit` (skipped under ASan, which reserves
its own shadow mapping).

**Not fuzzed here, deliberately:** `zip_extract` end-to-end extraction to
disk. Extraction performs filesystem writes; a path-traversal bug would
damage the workspace *during* the run instead of being reported. Archive
parsing and path normalisation are fuzzed read-only (`zip_read_entry`,
`zip_has_entry`, `zip_path_safe`); extraction behaviour is covered by
the package test suite (`tests/package.sh` negative batteries). This is
an explicitly incomplete area, not a solved one.

## Running

```sh
make fuzz-smoke        # standalone gcc driver, all 7 targets, ~seconds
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
2. Add a deterministic regression test: a `.por`/`.pbc`/`.json` case in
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
