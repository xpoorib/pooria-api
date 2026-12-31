#!/usr/bin/env bash
# Build and run every fuzz target under Clang's libFuzzer + ASan/UBSan.
#
#   bash fuzz/libfuzzer.sh [runs]     # default 20000 runs per target
#
# Used by the CI "fuzz" job; requires clang.  Failures are real findings
# (crash/hang/OOM) and fail the job.  No coverage numbers are claimed.
set -u
cd "$(dirname "$0")/.."

RUNS="${1:-20000}"
CC_BIN="${FUZZ_CC:-clang}"
OUT=fuzz/build
mkdir -p "$OUT" fuzz/crashes

if ! command -v "$CC_BIN" >/dev/null 2>&1; then
  echo "::error::fuzz: compiler '$CC_BIN' not found on PATH"
  exit 2
fi
echo "fuzz: compiler = $($CC_BIN --version | head -1)"

# src/stdlib_gen.c is generated (lib/*.pooria -> C) and not in the checkout
if ! make src/stdlib_gen.c; then
  echo "::error::fuzz: failed to generate src/stdlib_gen.c"
  exit 2
fi

CORE="src/common.c src/source.c src/lexer.c src/type.c src/parser.c src/sema.c src/codegen.c src/lower.c src/bc.c src/format.c src/verify.c src/value.c src/gc.c src/vm.c src/natives.c src/stdlib_gen.c src/compile.c src/disasm.c"
PKG="src/fs.c src/sha256.c src/json.c src/semver.c src/manifest.c src/lockfile.c src/zip.c src/http.c src/registry.c src/resolver.c src/pkgman.c src/publish.c src/cmd_pkg.c"

fail=0
for t in lexer parser sema pbc json zip zipextract manifest; do
  case "$t" in
    lexer|parser|sema) corpus=fuzz/corpus/src ;;
    pbc) corpus=fuzz/corpus/pbc ;;
    json) corpus=fuzz/corpus/json ;;
    zip) corpus=fuzz/corpus/zip ;;
    zipextract) corpus=fuzz/corpus/zip ;;
    manifest) corpus=fuzz/corpus/manifest ;;
  esac
  bin="$OUT/lf-$t"
  echo "== libFuzzer target: $t"
  # shellcheck disable=SC2086
  if ! build_out=$("$CC_BIN" -std=c11 -O1 -g -Isrc -fsanitize=fuzzer,address,undefined \
       -DFUZZ_LIBFUZZER "-DFUZZ_TARGET=\"$t\"" \
       fuzz/targets.c $CORE $PKG -lm -o "$bin" 2>&1); then
    echo "  build failed"
    echo "$build_out" | sed 's/^/  /' | head -40
    # surface the compiler error through check annotations (raw job logs
    # are not retrievable from every sandbox)
    echo "$build_out" | head -20 | sed 's/^/::error::fuzz-build: /'
    echo "::error::libFuzzer build failed for target $t (compiler: $CC_BIN)"
    fail=1
    continue
  fi
  if ! run_out=$("$bin" "$corpus" -runs="$RUNS" -max_len=8192 -timeout=2 \
       -artifact_prefix="fuzz/crashes/$t-" 2>&1); then
    echo "  FINDING in $t (artifact in fuzz/crashes/)"
    echo "$run_out" | tail -20 | sed 's/^/  /'
    echo "$run_out" | tail -5 | sed 's/^/::error::fuzz-finding: /'
    echo "::error::libFuzzer finding in target $t"
    fail=1
  fi
done
exit $fail
