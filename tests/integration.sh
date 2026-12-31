#!/usr/bin/env bash
# POORIA integration tests: golden runs through the real `por` binary.
set -u
cd "$(dirname "$0")/.."

POR=./por
[ -x "$POR" ] || POR=./por.exe   # Windows links produce por.exe
# portable python (the CRC-corruption step) and a native-friendly temp
# form for paths embedded inside generated .pooria sources (MSYS2 converts
# argv paths itself, but not text inside files)
PYTHON=${PYTHON:-python3}
command -v "$PYTHON" >/dev/null 2>&1 || PYTHON=python
TMP=$(mktemp -d)
# one path form everywhere: m-form on MSYS2 (native por.exe does not
# convert env values or text embedded in generated .pooria sources),
# unchanged on Linux
if command -v cygpath >/dev/null 2>&1; then
  TMP="$(cygpath -m "$TMP")"
fi
trap 'rm -rf "$TMP"' EXIT
pass=0
fail=0

# check NAME EXPECTED_STATUS EXPECTED_OUTPUT COMMAND...
check() {
  local name="$1" want_status="$2" want_out="$3"
  shift 3
  local out status
  out=$("$@" 2>"$TMP/err")
  status=$?
  if [ "$status" != "$want_status" ]; then
    echo "FAIL $name: status $status, want $want_status"
    echo "  stderr: $(head -3 "$TMP/err")"
    fail=$((fail+1)); return
  fi
  if [ "$want_out" != "(ignore)" ] && [ "$out" != "$want_out" ]; then
    echo "FAIL $name: output mismatch"
    echo "  want: $(printf '%q' "$want_out")"
    echo "  got:  $(printf '%q' "$out")"
    fail=$((fail+1)); return
  fi
  pass=$((pass+1))
}

# --- hello ---------------------------------------------------------------
cat > "$TMP/hello.pooria" <<'EOF'
print("Hello, POORIA!").
EOF
check "hello" 0 "Hello, POORIA!" $POR run "$TMP/hello.pooria"

# --- arithmetic, control flow -------------------------------------------
cat > "$TMP/basics.pooria" <<'EOF'
let x be 10.
let y as Int be 3.
print(x + y).
print(x * y).
print(x / y).
print(x % y).
if x > y then print("gt"). else print("le"). end
let i as Int be 0.
while i < 3 do
  set i to i + 1.
end
print(i).
let acc be 0.
for k from 1 to 4 do
  set acc to acc + k.
end
print(acc).
EOF
check "basics" 0 "$(printf '13\n30\n3\n1\ngt\n3\n10')" $POR run "$TMP/basics.pooria"

# --- functions, closures, recursion -------------------------------------
cat > "$TMP/funcs.pooria" <<'EOF'
function add(a as Int, b as Int) as Int
  return a + b.
end
print(add(2, 3)).
function make_counter() as Func
  let n be 0.
  return function() as Int
    set n to n + 1.
    return n.
  end.
end
let c be make_counter().
print(c()).
print(c()).
function fib(n as Int) as Int
  if n < 2 then return n. end
  return fib(n - 1) + fib(n - 2).
end
print(fib(15)).
EOF
check "funcs" 0 "$(printf '5\n1\n2\n610')" $POR run "$TMP/funcs.pooria"

# --- records, lists, maps ------------------------------------------------
cat > "$TMP/data.pooria" <<'EOF'
use Collections.
type Point { x as Int, y as Int }
let p be Point { x: 3, y: 4 }.
print(p.x + p.y).
let xs be [1, 2, 3].
Collections.list_push(xs, 4).
print(len(xs)).
print(xs[3]).
let m be { "a": 5 }.
set m["b"] to 6.
print(m["a"] + m["b"]).
print(len(Collections.map_keys(m))).
EOF
check "data" 0 "$(printf '7\n4\n4\n11\n2')" $POR run "$TMP/data.pooria"

# --- strings and standard library ---------------------------------------
cat > "$TMP/std.pooria" <<'EOF'
use Strings.
use Math.
use Time.
print(Strings.upper("hi")).
print(Strings.slice("abcdef", 1, 3)).
print(Math.sqrt(9.0)).
print(Math.floor(2.7)).
print(to_text(1 + 2)).
print(type_of(1.5)).
print(len([1, 2, 3])).
EOF
check "stdlib" 0 "$(printf 'HI\nbc\n3.0\n2\n3\nNum\n3')" $POR run "$TMP/std.pooria"

# --- errors: attempt/rescue and uncaught --------------------------------
cat > "$TMP/err1.pooria" <<'EOF'
attempt
  let d be 1 / 0.
rescue e as Error
  print(e.message).
end
print("after").
EOF
check "rescue" 0 "$(printf 'division by zero\nafter')" $POR run "$TMP/err1.pooria"

cat > "$TMP/err2.pooria" <<'EOF'
print("before").
raise "boom".
EOF
check "uncaught" 1 "(ignore)" $POR run "$TMP/err2.pooria"
# trace must mention the raise
if grep -q "boom" "$TMP/err" && grep -q "at " "$TMP/err"; then
  pass=$((pass+1))
else
  echo "FAIL uncaught: stderr missing trace"; fail=$((fail+1))
fi

# --- compile errors ------------------------------------------------------
cat > "$TMP/bad.pooria" <<'EOF'
let x be "text" + 1.
EOF
check "type-error" 1 "(ignore)" $POR check "$TMP/bad.pooria"
if grep -q "error" "$TMP/err"; then pass=$((pass+1)); else
  echo "FAIL type-error: no diagnostic"; fail=$((fail+1)); fi

cat > "$TMP/bad2.pooria" <<'EOF'
print(undefined_name).
EOF
check "undef-name" 1 "(ignore)" $POR check "$TMP/bad2.pooria"
if grep -q "undefined name" "$TMP/err"; then pass=$((pass+1)); else
  echo "FAIL undef-name: wrong diagnostic"; fail=$((fail+1)); fi

# --- por test runner + prelude assert -----------------------------------
PT="$TMP/pt"
mkdir -p "$PT/sub"
cat > "$PT/good_test.pooria" <<'EOF'
assert(1 + 1 == 2, "math still works").
print("noise from a passing test").
EOF
cat > "$PT/sub/also_test.pooria" <<'EOF'
assert(len("abcd") == 4, "len works").
EOF
cat > "$PT/bad_test.pooria" <<'EOF'
assert(2 + 2 == 5, "deliberate failure").
EOF
cat > "$PT/broken_test.pooria" <<'EOF'
let x be
EOF
if $POR test "$PT" > "$TMP/pt.out" 2>&1; then pt_rc=0; else pt_rc=$?; fi
if [ "$pt_rc" = 1 ] \
   && grep -q "PASS.*good_test.pooria" "$TMP/pt.out" \
   && grep -q "PASS.*sub/also_test.pooria" "$TMP/pt.out" \
   && grep -q "FAIL.*bad_test.pooria.*\[run\]" "$TMP/pt.out" \
   && grep -q "FAIL.*broken_test.pooria.*\[compile\]" "$TMP/pt.out" \
   && grep -q "assertion failed: deliberate failure" "$TMP/pt.out" \
   && grep -q "2 passed, 2 failed" "$TMP/pt.out"; then
  pass=$((pass+1))
else
  echo "FAIL por-test: rc=$pt_rc"; cat "$TMP/pt.out"; fail=$((fail+1))
fi
# JSON report
if $POR test "$PT" --json > "$TMP/pt.json" 2>/dev/null; then pt_rc=0; else pt_rc=$?; fi
if [ "$pt_rc" = 1 ] \
   && grep -q '"status": "fail"' "$TMP/pt.json" \
   && grep -q '"stage": "compile"' "$TMP/pt.json" \
   && grep -q '"passed": 2' "$TMP/pt.json" \
   && grep -q '"failed": 2' "$TMP/pt.json"; then
  pass=$((pass+1))
else
  echo "FAIL por-test-json: rc=$pt_rc"; cat "$TMP/pt.json"; fail=$((fail+1))
fi
# a suite with only passing tests exits 0
PTOK="$TMP/ptok"
mkdir -p "$PTOK"
cp "$PT/good_test.pooria" "$PT/sub/also_test.pooria" "$PTOK/"
if $POR test "$PTOK" > "$TMP/ptok.out" 2>&1 \
   && grep -q "2 passed, 0 failed" "$TMP/ptok.out"; then
  pass=$((pass+1))
else
  echo "FAIL por-test-pass: "; cat "$TMP/ptok.out"; fail=$((fail+1))
fi
# no tests found -> exit 2
PTNONE="$TMP/ptnone"
mkdir -p "$PTNONE"
if $POR test "$PTNONE" >/dev/null 2>&1; then
  echo "FAIL por-test-none: expected exit 2"; fail=$((fail+1))
else
  pass=$((pass+1))
fi

# --- por fmt: format, idempotency, comments, check mode -----------------
FM="$TMP/fm"
FM_POR="$(cd "$(dirname "$POR")" && pwd)/por"
mkdir -p "$FM"
cp examples/*.pooria "$FM/"
if $POR fmt "$FM" > "$TMP/fm.out" 2>&1; then fm_rc=0; else fm_rc=$?; fi
fm_ok=1
[ "$fm_rc" = 0 ] || fm_ok=0
# every formatted example still checks and is already canonical
for f in "$FM"/*.pooria; do
  $POR check "$f" >/dev/null 2>&1 || { echo "fmt: check failed for $f"; fm_ok=0; }
done
$POR fmt --check "$FM" >/dev/null 2>&1 || { echo "fmt: not idempotent"; fm_ok=0; }
# run output must be unchanged by formatting
for name in fizzbuzz showcase stats wordcount; do
  a="$TMP/fm_orig_$name.txt"; b="$TMP/fm_new_$name.txt"
  ( cd examples && "../$POR" run $name.pooria ) > "$a" 2>&1 || true
  ( cd "$FM" && "$FM_POR" run $name.pooria ) > "$b" 2>&1 || true
  cmp -s "$a" "$b" || { echo "fmt: run output changed for $name"; fm_ok=0; }
done
if [ "$fm_ok" = 1 ]; then pass=$((pass+1)); else fail=$((fail+1)); fi

# comments are preserved
CF="$TMP/fmc.pooria"
cat > "$CF" <<'EOF'
# header
let x be 1.  # trailing
function f(a as Int) as Int
  # inside
  return a.
end
EOF
$POR fmt "$CF" >/dev/null 2>&1 \
  && grep -q "# header" "$CF" \
  && grep -q "# trailing" "$CF" \
  && grep -q "# inside" "$CF" \
  && $POR fmt --check "$CF" >/dev/null 2>&1 \
  && $POR check "$CF" >/dev/null 2>&1 \
  && pass=$((pass+1)) || { echo "FAIL fmt comments"; fail=$((fail+1)); }

# --check flags a non-canonical file with exit 1; syntax errors exit 2
NF="$TMP/fmn.pooria"
printf 'let    x   be\t1+2*3.\n' > "$NF"
$POR fmt --check "$NF" >/dev/null 2>&1; nf_rc=$?
[ "$nf_rc" = 1 ] && pass=$((pass+1)) || { echo "FAIL fmt-check rc=$nf_rc"; fail=$((fail+1)); }
BF="$TMP/fmb.pooria"
printf 'let x be .\n' > "$BF"
cp "$BF" "$BF.expect"
$POR fmt "$BF" >/dev/null 2>&1; bf_rc=$?
if [ "$bf_rc" = 2 ] && cmp -s "$BF" "$BF.expect"; then
  pass=$((pass+1))
else
  echo "FAIL fmt-syntax: rc=$bf_rc (want 2, file must be untouched)"; fail=$((fail+1))
fi

# --- GC stress: collect on every allocation (root tracking) -------------
cat > "$TMP/gcstress.pooria" <<'EOF'
use Collections.
type Box { n as Int, label as Text }
function add_up(xs as List[Int]) as Int
  let total be 0.
  for x in xs do
    set total to total + x.
  end
  return total.
end
let xs as List[Int] be [1, 2, 3, 4].
let m as Map[Text, Int] be { "a": 1, "b": 2 }.
let b be Box { n: 7, label: "seven" }.
let msgs be [].
let i be 0.
while i < 50 do
  Collections.push(msgs, "item " + to_text(i)).
  set i to i + 1.
end
attempt
  let z be 10 / 0.
rescue e as Error
  print(e.message).
end
print(add_up(xs)).
print(len(msgs) + len(m) + b.n).
print(b.label + " " + to_text(msgs[49])).
EOF
expected=$($POR run "$TMP/gcstress.pooria" 2>&1)
actual=$(POR_GC_STRESS=1 $POR run "$TMP/gcstress.pooria" 2>&1)
if [ "$expected" = "$actual" ] && printf '%s' "$actual" | grep -q "division by zero"; then
  pass=$((pass+1))
else
  echo "FAIL gc-stress: mismatch or wrong output"
  echo "expected: $expected"
  echo "actual:   $actual"
  fail=$((fail+1))
fi

# --- cyclic value printing (Phase 3: was a SIGSEGV) ---------------------
cat > "$TMP/cycle.pooria" <<'EOF'
use Collections.
let l be [].
Collections.push(l, l).
print("built").
print(l).
EOF
if $POR run "$TMP/cycle.pooria" > "$TMP/cyc.out" 2>&1 \
   && grep -q "^built$" "$TMP/cyc.out" \
   && grep -q "\.\.\." "$TMP/cyc.out"; then
  pass=$((pass+1))
else
  echo "FAIL cycle-print: expected bounded output, got:"; cat "$TMP/cyc.out"
  fail=$((fail+1))
fi

# --- .pbc build / verify / run / dis ------------------------------------
cat > "$TMP/prog.pooria" <<'EOF'
function square(n as Int) as Int
  return n * n.
end
print(square(9)).
EOF
check "build" 0 "(ignore)" $POR build "$TMP/prog.pooria" -o "$TMP/prog.pbc"
check "pbc-run" 0 "81" $POR run "$TMP/prog.pbc"
$POR dis "$TMP/prog.pbc" > "$TMP/dis.txt" 2>"$TMP/err"
if [ $? -eq 0 ] && grep -q "square" "$TMP/dis.txt"; then pass=$((pass+1))
else echo "FAIL pbc-dis: no proto in listing"; fail=$((fail+1)); fi
# corrupt the CRC and expect rejection
"$PYTHON" - "$TMP/prog.pbc" <<'PY'
import sys
p = sys.argv[1]
b = bytearray(open(p, 'rb').read())
b[14] ^= 0xFF  # crc32 field
open(p, 'wb').write(b)
PY
check "pbc-corrupt" 1 "(ignore)" $POR run "$TMP/prog.pbc"

# malformed .pbc files: bad magic and truncation must be rejected cleanly
printf 'NOPE-not-bytecode' > "$TMP/bad.pbc"
check "pbc-bad-magic" 1 "(ignore)" $POR run "$TMP/bad.pbc"
head -c 10 "$TMP/prog.pbc" > "$TMP/trunc.pbc"
check "pbc-truncated" 1 "(ignore)" $POR run "$TMP/trunc.pbc"

# parser error recovery: several syntax errors are reported at once,
# and the file still fails as a whole
cat > "$TMP/multi.pooria" <<'EOF'
let x be .
let y be .
use 123.
print(1).
EOF
check "syntax-multi-error" 1 "(ignore)" $POR check "$TMP/multi.pooria"
nerr=$($POR check "$TMP/multi.pooria" 2>&1 | grep -c "error:")
if [ "$nerr" -ne 3 ]; then
  echo "syntax-multi-error-diagnostics FAIL: want 3, got $nerr"
  exit 1
fi
echo "syntax-multi-error-diagnostics 3"

# --- multi-module programs ----------------------------------------------
mkdir -p "$TMP/mods"
cat > "$TMP/mods/helpers.pooria" <<'EOF'
function triple(n as Int) as Int
  return n * 3.
end
fix VERSION be "1.0".
EOF
cat > "$TMP/mods/main.pooria" <<'EOF'
use "helpers".
print(helpers.triple(14)).
print(helpers.VERSION).
EOF
check "modules" 0 "$(printf '42\n1.0')" $POR run "$TMP/mods/main.pooria"

# --- cycle detection -----------------------------------------------------
cat > "$TMP/mods/a.pooria" <<'EOF'
use "b".
EOF
cat > "$TMP/mods/b.pooria" <<'EOF'
use "a".
EOF
check "import-cycle" 1 "(ignore)" $POR check "$TMP/mods/a.pooria"
if grep -qi "cyclic" "$TMP/err"; then pass=$((pass+1)); else
  echo "FAIL import-cycle: no cyclic diagnostic"; fail=$((fail+1)); fi

# --- REPL session (declarations persist) ---------------------------------
printf 'let a be 20.\na + 22.\n:q\n' | $POR repl > "$TMP/repl.txt" 2>"$TMP/repl.err"
if grep -q "42" "$TMP/repl.txt"; then pass=$((pass+1))
else
  echo "FAIL repl: expected 42, got: $(cat "$TMP/repl.txt")"; fail=$((fail+1))
fi

# --- REPL multi-line input ----------------------------------------------
printf 'function double(n as Int) as Int\n  return n * 2.\nend\ndouble(21).\n:q\n' | $POR repl > "$TMP/repl2.txt" 2>"$TMP/repl2.err"
if grep -q "42" "$TMP/repl2.txt"; then pass=$((pass+1))
else
  echo "FAIL repl-multiline: expected 42, got: $(cat "$TMP/repl2.txt")"; fail=$((fail+1))
fi

# --- exit codes ----------------------------------------------------------
cat > "$TMP/exit9.pooria" <<'EOF'
use IO.
IO.exit(9).
EOF
check "exit-code" 9 "(ignore)" $POR run "$TMP/exit9.pooria"

# --- Int -> Num widening (runtime conversion) ---------------------------
cat > "$TMP/widen.pooria" <<'EOF'
use Math.
use Collections.
let n as Num be 7.
print(n * 2.0).
print(Math.sqrt(4)).
function mean(xs as List[Int]) as Num
  let t as Num be Collections.sum(xs).
  let c as Num be len(xs).
  return t / c.
end
print(mean([1, 2, 3, 4])).
EOF
check "widening" 0 "$(printf '14.0\n2.0\n2.5')" $POR run "$TMP/widen.pooria"

# --- GC stress: heavy allocation forces collections ----------------------
cat > "$TMP/gc.pooria" <<'EOF'
use Collections.
function make_list(n as Int) as List[Any]
  let out be [].
  let i as Int be 0.
  while i < n do
    Collections.list_push(out, [i, i, i]).
    set i to i + 1.
  end
  return out.
end
let total be 0.
let round be 0.
while round < 50 do
  let xs be make_list(200).
  set total to total + len(xs).
  set round to round + 1.
end
print(total).
EOF
check "gc-stress" 0 "10000" $POR run "$TMP/gc.pooria"

# --- resource limits: deep input fails with a diagnostic, not a crash ----
{ i=0; while [ $i -lt 12001 ]; do printf 'print('; i=$((i+1)); done
  printf '1'
  i=0; while [ $i -lt 12001 ]; do printf ')'; i=$((i+1)); done
  printf '.\n'; } > "$TMP/deepexpr.pooria"
check "limit-expr-nesting" 1 "(ignore)" $POR check "$TMP/deepexpr.pooria"
cp "$TMP/err" "$TMP/last.err"
check "limit-expr-nesting-msg" 0 "1" grep -c "expression too deeply nested" "$TMP/last.err"

{ printf 'let x be '; i=1
  while [ $i -le 16001 ]; do if [ $i -gt 1 ]; then printf '+'; fi; printf '1'; i=$((i+1)); done
  printf '.\n'; } > "$TMP/deepchain.pooria"
check "limit-chain" 1 "(ignore)" $POR check "$TMP/deepchain.pooria"
cp "$TMP/err" "$TMP/last.err"
check "limit-chain-msg" 0 "1" grep -c "expression too deeply nested" "$TMP/last.err"

{ i=0; while [ $i -lt 10001 ]; do printf 'while true do\n'; i=$((i+1)); done
  printf 'print(1).\n'
  i=0; while [ $i -lt 10001 ]; do printf 'end\n'; i=$((i+1)); done; } > "$TMP/deepblock.pooria"
check "limit-block-nesting" 1 "(ignore)" $POR check "$TMP/deepblock.pooria"
cp "$TMP/err" "$TMP/last.err"
check "limit-block-nesting-msg" 0 "1" grep -c "nested too deeply" "$TMP/last.err"

# --- import paths: ../ segments must not disable source fallback -----------
mkdir -p "$TMP/pkg/lib" "$TMP/imp"
printf 'function twice(n as Int) as Int\n  return n * 2.\nend\n' > "$TMP/pkg/lib/util.pooria"
printf 'use "../pkg/lib/util".\nprint(util.twice(21)).\n' > "$TMP/imp/main.pooria"
check "import-parent-pooria-ext" 0 "42" $POR run "$TMP/imp/main.pooria"

# Legacy .por modules remain importable, both by extensionless fallback and
# by an explicit path, while new entry files use .pooria.
mkdir -p "$TMP/legacy/lib" "$TMP/legacy/app"
printf 'function twice(n as Int) as Int\n  return n * 2.\nend\n' > "$TMP/legacy/lib/util.por"
printf 'use "../lib/util".\nprint(util.twice(21)).\n' > "$TMP/legacy/app/main.pooria"
check "import-legacy-por-fallback" 0 "42" $POR run "$TMP/legacy/app/main.pooria"
printf 'use "../lib/util.por".\nprint(util.twice(21)).\n' > "$TMP/legacy/app/explicit.pooria"
check "import-explicit-legacy-por" 0 "42" $POR run "$TMP/legacy/app/explicit.pooria"

# --- stdlib edge semantics (spec section 12) -----------------------------
# Slice clamping, find/count edge cases, sort, higher-order functions,
# catchable native faults. count("", "") must return instantly (it used
# to loop forever).
cat > "$TMP/stdlib_edges.pooria" <<'EOF'
use Strings.
use Collections.
use Math.
use Files.
use Time.

print(Strings.slice("hello", 10, 20)).
print(Strings.slice("hello", -3, 99)).
print(Strings.slice("hello", 3, 1)).
print(Strings.find("hello", "zz")).
print(Strings.find("hello", "")).
print(Strings.replace("abc", "", "x")).
print(Strings.count("abc", "")).
print(Strings.count("aaa", "aa")).
print(Strings.join(Strings.split("a,b,c", ","), "|")).
print(Strings.split("abc", "")).
print(Strings.capitalize("hi there")).
print(Strings.reverse("abc")).

print(Collections.sort([3,1,2])).
print(Collections.reverse([1,2,3])).
print(Collections.cmp(1, 2)).
print(Collections.eq("a", "a")).
print(Collections.sum([1,2,3])).
print(Collections.map_list([1,2,3], function(x as Int) as Int
  return x * 2.
end)).
print(Collections.filter([1,2,3,4], function(x as Int) as Bool
  return x / 2 * 2 == x.
end)).
print(Collections.reduce([1,2,3], 0, function(a as Int, b as Int) as Int
  return a + b.
end)).
print(Collections.any([1,3], function(x as Int) as Bool
  return x > 2.
end)).
print(Collections.all([1,3], function(x as Int) as Bool
  return x > 2.
end)).

print(Math.sign(-2)).
print(Math.sign(0)).
print(Math.clamp(5, 1, 3)).
print(Math.floor(1.9)).
print(Math.log(Math.exp(2.0))).

attempt
  let xs be [1, 2].
  let v be Collections.remove_at(xs, 5).
rescue e as Error
  print("caught " + e.message).
end

attempt
  let t be Strings.repeat("x", 1000000000).
rescue e as Error
  print("caught " + e.message).
end

attempt
  let t be Files.read("no-such-file-here-xyz").
rescue e as Error
  print("caught " + e.message).
end

let t0 be Time.clock().
print(Time.elapsed(t0) >= 0.0).
EOF
check "stdlib-edges" 0 "$(printf '\nhello\n\n-1\n0\nabc\n0\n1\na|b|c\n[a, b, c]\nHi there\ncba\n[1, 2, 3]\n[3, 2, 1]\n-1\ntrue\n6\n[2, 4, 6]\n[2, 4]\n6\ntrue\nfalse\n-1\n0\n3.0\n1\n2.0\ncaught list_remove_at: index 5 out of bounds (length 2)\ncaught str_repeat: result too large\ncaught read_file: cannot read \"no-such-file-here-xyz\"\ntrue')" \
  $POR run "$TMP/stdlib_edges.pooria"

# --- Files module roundtrip (regression: read_lines used a bare,        ---
# --- unresolved `split` name, so `use Files.` failed for every program) --
cat > "$TMP/files.pooria" <<EOF
use Files.
Files.write("$TMP/f.txt", "a\nb\nc").
print(Files.exists("$TMP/f.txt")).
print(Files.read_lines("$TMP/f.txt")).
print(Files.is_file("$TMP/f.txt")).
print(Files.is_dir("$TMP")).
Files.append("$TMP/f.txt", "\nd").
print(len(Files.read_lines("$TMP/f.txt"))).
Files.mkdir("$TMP/newdir").
print(Files.is_dir("$TMP/newdir")).
Files.remove("$TMP/f.txt").
print(Files.exists("$TMP/f.txt")).
attempt
  let t be Files.read("$TMP/missing.txt").
rescue e as Error
  print("caught-io").
end
EOF
check "files-roundtrip" 0 "$(printf 'true\n[a, b, c]\ntrue\ntrue\n4\ntrue\nfalse\ncaught-io')" \
  $POR run "$TMP/files.pooria"

# --- Phase 2: top-level function hoisting (mutual recursion) -----------
cat > "$TMP/mr.pooria" <<'EOF'
function even(n as Int) as Bool
  if n == 0 then return true. end
  return odd(n - 1).
end
function odd(n as Int) as Bool
  if n == 0 then return false. end
  return even(n - 1).
end
print(even(10)).
print(odd(10)).
EOF
check "mutual-recursion" 0 "$(printf 'true\nfalse')" $POR run "$TMP/mr.pooria"

# --- Phase 2: arithmetic/comparison through Any (spec 5.3) --------------
cat > "$TMP/any.pooria" <<'EOF'
let a as Any be 1.
let b be a + 2.5.
print(b).
let c be a + 3.
print(c).
let d as Any be 9.
print(d < 10).
EOF
check "any-arithmetic" 0 "$(printf '3.5\n4.0\ntrue')" $POR run "$TMP/any.pooria"

# --- T-1: literal element join (spec 5.2) -------------------------------
cat > "$TMP/join.pooria" <<'EOF'
let l as List[Num] be [1, 2.5].
print(l[0] + l[1]).
let empty as List[Int] be [].
print(len(empty)).
EOF
check "literal-join" 0 "$(printf '3.5\n0')" $POR run "$TMP/join.pooria"

# --- directory symlink loop: tree walkers must not follow symlinks ------
# (regression: `por test .` used stat() and collected the same *_test.pooria
# dozens of times through a loop before hitting PATH_MAX)
if command -v ln >/dev/null 2>&1 && ln -s . "$TMP/sl" 2>/dev/null; then
  rm -f "$TMP/sl"
  mkdir -p "$TMP/slroot/sub"
  ln -s .. "$TMP/slroot/sub/up"
  cat > "$TMP/slroot/a_test.pooria" <<'EOF'
assert(true, "symlink loop test").
EOF
  check "symlink-loop-test-discovery" 0 "$(printf 'PASS  ./a_test.pooria (0ms)')" \
    bash -c 'cd "$1" && "$2" test . | head -1' _ "$TMP/slroot" "$(pwd)/por"
  rm -rf "$TMP/slroot"
fi

echo "integration: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
