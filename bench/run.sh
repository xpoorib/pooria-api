#!/usr/bin/env bash
# POORIA micro-benchmark driver. See bench/README.md for methodology and
# the honesty rules (no cross-language claims from these numbers).
set -u
cd "$(dirname "$0")/.." || exit 1

POR=./por
[ -x "$POR" ] || POR=./por.exe   # Windows links produce por.exe
RUNS=7          # measured runs per case (after one warmup)

[ -x "$POR" ] || { echo "bench: ./por missing — run make first" >&2; exit 1; }

# median + min of the sample list, in microseconds
summarize() {
  printf '%s\n' "$@" | sort -n | awk '
    { a[NR] = $1 }
    END {
      if (NR % 2) med = a[(NR + 1) / 2];
      else         med = int((a[NR / 2] + a[NR / 2 + 1]) / 2);
      printf "%d %d", med, a[1];
    }'
}

# time_cmd LABEL CMD... -> warmup + RUNS; prints "label<TAB>med_us min_us"
time_cmd() {
  local label="$1"; shift
  local -a samples=()
  local i start end
  if ! "$@" >/dev/null 2>&1; then
    echo "BENCH-FAIL $label" >&2
    return 1
  fi
  for ((i = 0; i < RUNS; i++)); do
    start=$(date +%s%N)
    "$@" >/dev/null 2>&1 || { echo "BENCH-FAIL $label" >&2; return 1; }
    end=$(date +%s%N)
    samples+=( $(( (end - start) / 1000 )) )   # microseconds
  done
  printf '%s\t%s\n' "$label" "$(summarize "${samples[@]}")"
}

# deterministic compile target: 2000 small functions
TARGET=bench/.target.pooria
{
  i=1
  while [ "$i" -le 2000 ]; do
    printf 'function f%d(n as Int) as Int\n  return n + %d.\nend\n' "$i" "$i"
    i=$((i + 1))
  done
  printf 'print(f1(1)).\n'
} > "$TARGET"

RESULTS=()
echo "POORIA benchmarks — median/min of $RUNS runs after 1 warmup (microseconds)"
echo
printf '%-34s %10s %10s\n' "case" "median_us" "min_us"

run_case() {
  local out
  out=$(time_cmd "$@") || return 1
  RESULTS+=("$out")
  local label=${out%%$'\t'*} stats=${out#*$'\t'}
  printf '%-34s %10s %10s\n' "$label" ${stats%% *} ${stats#* }
}

run_case "startup (por help)" "$POR" help
run_case "compile 2000-function file" "$POR" check "$TARGET"
for f in bench/fib.pooria bench/loop.pooria bench/floats.pooria bench/strings.pooria \
         bench/list.pooria bench/map.pooria bench/gc.pooria; do
  run_case "run ${f#bench/}" "$POR" run "$f"
done

echo
echo "Notes: single machine, -O2 build; numbers are machine-dependent."
echo "Compare only against earlier runs of this same script on the same host."
echo "Never quote these as cross-language performance claims (bench/README.md)."
