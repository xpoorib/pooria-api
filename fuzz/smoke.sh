#!/usr/bin/env bash
# Bounded smoke run of every POORIA fuzz target.
#
# Each target gets a fixed seed (deterministic replay) and a small
# iteration budget so the whole suite stays CI-friendly.  Any crash,
# sanitizer finding, hang (per-input alarm), or abort is a failure: the
# offending input is copied to fuzz/crashes/ and the exact reproduction
# command is printed.
#
# This is a smoke suite, not a coverage claim.  See fuzz/README.md.
set -u
cd "$(dirname "$0")/.."

BIN="${FUZZ_BIN:-./fuzz/pfuzz}"
SEED="${FUZZ_SEED:-20261213}"
ITERS="${FUZZ_ITERS:-3000}"
TIMEOUT_S="${FUZZ_TIMEOUT:-300}"

if [ ! -x "$BIN" ]; then
  echo "fuzz-smoke: $BIN not built (run: make fuzz-smoke)" >&2
  exit 2
fi

mkdir -p fuzz/crashes
fail=0

run_target() {
  t="$1"
  dir="$2"
  log="fuzz/.log.$t"
  # `timeout` is not available on stock macOS; the driver's per-input
  # alarm(2) still turns hangs into failures there
  if command -v timeout >/dev/null 2>&1; then
    set -- timeout "$TIMEOUT_S" "$BIN" "$t" --seed "$SEED" --iters "$ITERS" --corpus "$dir"
  else
    set -- "$BIN" "$t" --seed "$SEED" --iters "$ITERS" --corpus "$dir"
  fi
  if "$@" >/dev/null 2>"$log"; then
    echo "fuzz-smoke $t: ok ($ITERS iters, seed $SEED)"
  else
    rc=$?
    cp fuzz/.current "fuzz/crashes/$t-seed$SEED.bin" 2>/dev/null || true
    echo "fuzz-smoke $t: FAILED (exit $rc)"
    tail -n 3 "$log" 2>/dev/null
    echo "  input:  fuzz/crashes/$t-seed$SEED.bin"
    echo "  repro:  $BIN $t --seed $SEED --iters $ITERS --corpus $dir"
    fail=1
  fi
  rm -f "$log"
}

run_target lexer   fuzz/corpus/src
run_target parser  fuzz/corpus/src
run_target sema    fuzz/corpus/src
run_target pbc     fuzz/corpus/pbc
run_target json    fuzz/corpus/json
run_target zip     fuzz/corpus/zip
run_target zipextract fuzz/corpus/zip
run_target manifest fuzz/corpus/manifest

exit $fail
