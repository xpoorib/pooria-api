# POORIA benchmarks

Reproducible micro-benchmarks for the C implementation. They exist to
**measure before optimizing** and to track regressions over time — nothing
else.

## Run

```sh
make bench          # builds ./por if needed, then runs bench/run.sh
```

Output: median and minimum of 7 runs after 1 warmup, in microseconds, one
row per case.

## What is measured

| Case | What it exercises |
|---|---|
| `startup (por help)` | process start + CLI dispatch |
| `compile 2000-function file` | front end + sema + codegen on a deterministic generated file (`bench/.target.pooria`, rebuilt every run) |
| `fib.pooria` | recursive function calls (`fib(26)`) |
| `loop.pooria` | integer arithmetic loop (5 M iterations) |
| `floats.pooria` | `Num` arithmetic + native `sqrt` (1 M iterations) |
| `strings.pooria` | `join`/`length`/`push` over 20 k strings |
| `list.pooria` | list growth (200 k pushes) + full iteration |
| `map.pooria` | 100 k map inserts + 100 k lookups |
| `gc.pooria` | allocation churn: short-lived nested lists (GC pressure) |

Each program prints a checksum-ish result; a non-zero exit fails the run
(`BENCH-FAIL`), so dead or broken programs cannot silently pass.

## Honesty rules

- These numbers are **machine-dependent**. Compare only runs of this exact
  script on the same host.
- **Never** claim POORIA is faster/slower than another language from these
  numbers alone — that requires a fair, reviewed, cross-language harness.
- Optimization work starts only with a "before" measurement from this
  script, kept in the PR text.
- Add new cases as small `.pooria` programs here and register them in
  `run.sh`; keep each case under ~5 s on a typical dev machine.
