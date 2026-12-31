#!/usr/bin/env bash
# POORIA Language API tests (api/): the envelope protocol over real
# HTTP, CRUD + compiler jobs, the language->API->database chain driven
# through client.pooria/demo.pooria, persistence across a restart and the
# disabled-exec (501) path. Like tests/stdlib.sh this suite is POSIX:
# Windows CI runs unit/pkg/integration/package only.
set -u
cd "$(dirname "$0")/.."

POR=./por
[ -x "$POR" ] || POR=./por.exe
ROOTDIR="$PWD"
TMP=$(mktemp -d)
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
    echo "  stderr: $(head -5 "$TMP/err")"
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

# contains NAME EXPECTED_STATUS NEEDLE COMMAND...
contains() {
  local name="$1" want_status="$2" needle="$3"
  shift 3
  local out status
  out=$("$@" 2>"$TMP/err")
  status=$?
  if [ "$status" != "$want_status" ]; then
    echo "FAIL $name: status $status, want $want_status"
    echo "  stderr: $(head -5 "$TMP/err")"
    fail=$((fail+1)); return
  fi
  case "$out" in
    *"$needle"*) pass=$((pass+1)) ;;
    *)
      echo "FAIL $name: output does not contain '$needle'"
      echo "  got: $(printf '%q' "$out")"
      fail=$((fail+1)) ;;
  esac
}

wait_port() {
  local port="$1" tries="${2:-200}" i=0
  while [ "$i" -lt "$tries" ]; do
    if (exec 3<>"/dev/tcp/127.0.0.1/$port") 2>/dev/null; then
      exec 3>&- 3<&- 2>/dev/null
      return 0
    fi
    sleep 0.1
    i=$((i+1))
  done
  return 1
}

# wait_or_kill PID [tries]: let the server exit on its own, then kill it
# so a failed client can never hang the suite.
wait_or_kill() {
  local pid="$1" tries="${2:-30}" i=0
  while kill -0 "$pid" 2>/dev/null && [ "$i" -lt "$tries" ]; do
    sleep 0.1
    i=$((i+1))
  done
  if kill -0 "$pid" 2>/dev/null; then kill "$pid" 2>/dev/null; fi
  wait "$pid" 2>/dev/null
}

# start_server PORT DB [extra env...] — launches api/server.pooria and
# waits until it accepts connections. Echoes the PID.
start_server() {
  local port="$1" db="$2"; shift 2
  env "$@" POR_API_PORT="$port" POR_API_DB="$db" \
      POR_API_POR="$ROOTDIR/$POR" "$POR" api/server.pooria \
      > "$TMP/server-$port.log" 2>&1 &
  local pid=$!
  if wait_port "$port" 250; then
    echo "$pid"
    return 0
  fi
  echo "FAIL server did not listen on $port" >&2
  head -10 "$TMP/server-$port.log" >&2
  kill "$pid" 2>/dev/null
  wait "$pid" 2>/dev/null
  echo ""
  return 1
}

# get_check NAME URL WANT_CODE NEEDLE...
get_check() {
  local name="$1" url="$2" want="$3"; shift 3
  local code
  code=$(curl -s -o "$TMP/http.out" -w '%{http_code}' "$url")
  if [ "$code" != "$want" ]; then
    echo "FAIL $name: HTTP $code, want $want"
    echo "  body: $(head -c 300 "$TMP/http.out")"
    fail=$((fail+1)); return
  fi
  local n
  for n in "$@"; do
    if ! grep -qF -- "$n" "$TMP/http.out"; then
      echo "FAIL $name: body missing '$n'"
      echo "  body: $(head -c 300 "$TMP/http.out")"
      fail=$((fail+1)); return
    fi
  done
  pass=$((pass+1))
}

# post_check NAME URL JSON WANT_CODE NEEDLE...
post_check() {
  local name="$1" url="$2" body="$3" want="$4"; shift 4
  local code
  code=$(curl -s -o "$TMP/http.out" -w '%{http_code}' \
         -X POST -H 'Content-Type: application/json' -d "$body" "$url")
  if [ "$code" != "$want" ]; then
    echo "FAIL $name: HTTP $code, want $want"
    echo "  body: $(head -c 300 "$TMP/http.out")"
    fail=$((fail+1)); return
  fi
  local n
  for n in "$@"; do
    if ! grep -qF -- "$n" "$TMP/http.out"; then
      echo "FAIL $name: body missing '$n'"
      echo "  body: $(head -c 300 "$TMP/http.out")"
      fail=$((fail+1)); return
    fi
  done
  pass=$((pass+1))
}

# put_check NAME URL JSON WANT_CODE NEEDLE...
put_check() {
  local name="$1" url="$2" body="$3" want="$4"; shift 4
  local code
  code=$(curl -s -o "$TMP/http.out" -w '%{http_code}' \
         -X PUT -H 'Content-Type: application/json' -d "$body" "$url")
  if [ "$code" != "$want" ]; then
    echo "FAIL $name: HTTP $code, want $want"
    echo "  body: $(head -c 300 "$TMP/http.out")"
    fail=$((fail+1)); return
  fi
  local n
  for n in "$@"; do
    if ! grep -qF -- "$n" "$TMP/http.out"; then
      echo "FAIL $name: body missing '$n'"
      echo "  body: $(head -c 300 "$TMP/http.out")"
      fail=$((fail+1)); return
    fi
  done
  pass=$((pass+1))
}

# del_check NAME URL WANT_CODE NEEDLE... (NEEDLE may be empty)
del_check() {
  local name="$1" url="$2" want="$3"; shift 3
  local code
  code=$(curl -s -o "$TMP/http.out" -w '%{http_code}' -X DELETE "$url")
  if [ "$code" != "$want" ]; then
    echo "FAIL $name: HTTP $code, want $want"
    echo "  body: $(head -c 300 "$TMP/http.out")"
    fail=$((fail+1)); return
  fi
  local n
  for n in "$@"; do
    [ -z "$n" ] && continue
    if ! grep -qF -- "$n" "$TMP/http.out"; then
      echo "FAIL $name: body missing '$n'"
      fail=$((fail+1)); return
    fi
  done
  pass=$((pass+1))
}

# --- static checks ----------------------------------------------------------
contains "api check envelope" 0 "OK" $POR check api/envelope.pooria
contains "api check server" 0 "OK" $POR check api/server.pooria
contains "api check client" 0 "OK" $POR check api/client.pooria
contains "api check demo" 0 "OK" $POR check api/demo.pooria
contains "api check lsp" 0 "OK" $POR check api/lsp.pooria

# --- phase A: envelope protocol over real HTTP ------------------------------
PORT_A=$((19780 + ($$ % 100)))
SRV_A=$(start_server "$PORT_A" "$TMP/a.db")
[ -n "$SRV_A" ] || { echo "api: FAIL could not start phase A server"; exit 1; }
A="http://127.0.0.1:$PORT_A"

get_check "health" "$A/api/health" 200 '"ok":true' '"status":"up"'
get_check "version" "$A/api/version" 200 '"language":"pooria"' '"version":"0.1.0"' '"api":"1"' '"contract_version":"2.0"'
modules_body=$(curl -s "$A/api/modules")
modules_n=$(printf '%s' "$modules_body" | grep -o '"source":"lib/' | wc -l | tr -d '[:space:]')
if [ "$modules_n" = 16 ]; then pass=$((pass+1)); else
  echo "FAIL modules: $modules_n modules, want 16"; fail=$((fail+1)); fi
case "$modules_body" in
  *'"signature":"function status_of'*'"name":"status_of"'*) pass=$((pass+1)) ;;
  *) echo "FAIL modules: missing App.status_of entry"; fail=$((fail+1)) ;;
esac

post_check "create missing source" "$A/api/programs" '{"name":"x"}' 422 \
  '"code":"validation"' '"fields"' 'source is required'
post_check "create bad json" "$A/api/programs" '{bad json' 400 '"code":"bad_request"'
post_check "create non-object json" "$A/api/programs" '[]' 400 '"code":"bad_request"' 'request body must be a JSON object'
post_check "create ok" "$A/api/programs" \
  '{"name":"hello","source":"print(\"hello from the api\")."}' 201 \
  '"ok":true' '"id":1' '"name":"hello"'
get_check "get program" "$A/api/programs/1" 200 '"name":"hello"' '"print('
get_check "get bad id" "$A/api/programs/abc" 400 '"code":"bad_request"'
get_check "get missing" "$A/api/programs/999" 404 '"code":"not_found"'
get_check "unknown route" "$A/api/nope" 404 '"no route for GET /api/nope"'
code=$(curl -s -o "$TMP/http.out" -w '%{http_code}' -X POST "$A/api/health")
if [ "$code" = 405 ]; then pass=$((pass+1)); else
  echo "FAIL post health: HTTP $code, want 405"; fail=$((fail+1)); fi
put_check "put empty body" "$A/api/programs/1" '{}' 400 '"code":"bad_request"'
put_check "put unrelated fields" "$A/api/programs/1" '{"unrelated":true}' 400 \
  '"code":"bad_request"' 'must update at least one'
put_check "put rename keeps source" "$A/api/programs/1" '{"name":"hello2"}' 200 \
  '"name":"hello2"' 'hello from the api'
put_check "put explicit null" "$A/api/programs/1" '{"name":null}' 422 '"code":"validation"'
put_check "put missing program" "$A/api/programs/99" '{"name":"n"}' 404 '"code":"not_found"'

post_check "check good" "$A/api/check" '{"source":"print(42)."}' 200 '"ok":true' '"diagnostics":[]'
post_check "check bad" "$A/api/check" '{"source":"let x be = 2."}' 200 \
  '"ok":false' 'error' '<source>'
post_check "check missing source" "$A/api/check" '{}' 422 '"code":"validation"'

post_check "run ok" "$A/api/programs/1/run" '{}' 200 \
  '"exit_code":0' 'hello from the api' '"timed_out":false'
get_check "run history" "$A/api/programs/1/runs" 200 '"exit_code":0' '"timed_out":false'
get_check "runs of missing program" "$A/api/programs/99/runs" 404 '"code":"not_found"'

post_check "create spinner" "$A/api/programs" \
  '{"name":"spin","source":"use Time.\nwhile true do\n  Time.sleep(50).\nend"}' 201 '"id":2'
post_check "run timeout" "$A/api/programs/2/run" '{"timeout_ms":500}' 200 \
  '"timed_out":true' '"exit_code":-1'
post_check "run timeout wrong type" "$A/api/programs/2/run" '{"timeout_ms":"500"}' 422 \
  '"code":"validation"' 'must be an integer'
post_check "run timeout below range" "$A/api/programs/2/run" '{"timeout_ms":50}' 422 \
  '"code":"validation"' 'must be between 100'
post_check "run timeout above cap" "$A/api/programs/2/run" '{"timeout_ms":20000}' 422 \
  '"code":"validation"' 'must be between 100'

get_check "list has both" "$A/api/programs" 200 '"name":"hello2"' '"name":"spin"'
del_check "delete program" "$A/api/programs/1" 204
get_check "deleted is gone" "$A/api/programs/1" 404 '"code":"not_found"'
del_check "delete again" "$A/api/programs/1" 404 '"code":"not_found"'

wait_or_kill "$SRV_A" 20

# --- phase A2: persistence across a restart ---------------------------------
PORT_A2=$((19880 + ($$ % 100)))
SRV_A2=$(start_server "$PORT_A2" "$TMP/a.db")
[ -n "$SRV_A2" ] || { echo "api: FAIL could not restart phase A server"; exit 1; }
A2="http://127.0.0.1:$PORT_A2"
get_check "restart sees program" "$A2/api/programs" 200 '"name":"spin"'
get_check "restart sees runs" "$A2/api/programs/2/runs" 200 '"timed_out":true'
wait_or_kill "$SRV_A2" 20

# --- phase L: the LSP surface for pooria-lsp -------------------------------
# Completion/hover/signature/definition/references/rename/symbols/search
# are pure analysis (no compiler fork); check/format still fork `por`.
PORT_L=$((20180 + ($$ % 100)))
SRV_L=$(start_server "$PORT_L" "$TMP/l.db")
[ -n "$SRV_L" ] || { echo "api: FAIL could not start phase L server"; exit 1; }
L="http://127.0.0.1:$PORT_L"

get_check "capabilities" "$L/api/capabilities" 200 \
  '"position_encoding":"utf-8-bytes"' '"signatureHelp"' \
  '"documentSymbol"' '"client_side"' 'print(v as Any) as Void' \
  '64-bit signed integer.' '"contract_version":"2.0"' \
  '"engine":"pooria-ast-sema"' '"stable_ids":true' '"incremental":true' \
  '"multi_file":true' '"resolution":"semantic (compiler AST + scope analysis)"'

post_check "check structured" "$L/api/check" \
  '{"source":"let x be = 2."}' 200 \
  '"ok":false' '"severity":"error"' '"line":0' '"col":9' '"parsed":true' '<source>'
post_check "check clean structured" "$L/api/check" '{"source":"print(42)."}' 200 \
  '"ok":true' '"diagnostics":[]'

post_check "completion member" "$L/api/completion" \
  '{"source":"use Strings.\nlet x be Strings.","line":1,"col":17}' 200 \
  '"context":"member"' '"label":"split"' '"module":"Strings"' \
  '"split(t as Text, sep as Text) as List[Any]"'
post_check "completion keyword" "$L/api/completion" \
  '{"source":"whi","line":0,"col":3}' 200 '"label":"while"' '"kind":"keyword"'
post_check "completion after use" "$L/api/completion" \
  '{"source":"use Str","line":0,"col":7}' 200 '"context":"use"' '"label":"Strings"'
post_check "completion local decl" "$L/api/completion" \
  '{"source":"function foo(a as Int) as Int\n  return a.\nend\nfo","line":3,"col":2}' 200 \
  '"context":"default"' '"label":"foo"' '"kind":"function"'
post_check "completion non-module member" "$L/api/completion" \
  '{"source":"let x be 1.\nx.","line":1,"col":2}' 200 \
  '"context":"member"' '"items":[]'
post_check "completion missing col" "$L/api/completion" '{"source":"x","line":0}' 422 \
  '"code":"validation"'
post_check "completion negative line" "$L/api/completion" \
  '{"source":"x","line":-1,"col":0}' 422 '"code":"validation"'
post_check "hover integer-like position" "$L/api/hover" \
  '{"source":"print(1).","line":"0","col":"0"}' 200 '"found":true'
post_check "signature integer-like position" "$L/api/signature" \
  '{"source":"print(1).","line":"0","col":"0"}' 200 '"found":false'
post_check "hover fractional position" "$L/api/hover" \
  '{"source":"print(1).","line":0.5,"col":0}' 422 \
  '"code":"validation"' '"fields"' 'must be an integer'
post_check "signature negative position" "$L/api/signature" \
  '{"source":"print(1).","line":-1,"col":0}' 422 \
  '"code":"validation"' '"fields"' 'must be at least 0'

post_check "hover stdlib" "$L/api/hover" \
  '{"source":"use Strings.\nlet x be Strings.split(\"a\", \"b\").","line":1,"col":18}' 200 \
  '"found":true' '"kind":"function"' '"module":"Strings"' \
  '"signature":"split(t as Text, sep as Text) as List[Any]"' \
  '"source":"lib/Strings.pooria"' '"engine":"sema"'
post_check "hover prelude" "$L/api/hover" '{"source":"print(1).","line":0,"col":0}' 200 \
  '"kind":"prelude"' '"signature":"print(v as Any) as Void"' \
  'Write v to stdout'
post_check "hover local function" "$L/api/hover" \
  '{"source":"function foo(a as Int) as Int\n  return a.\nend\nlet y be foo(1).","line":3,"col":10}' 200 \
  '"kind":"function"' '"source":"<document>"' '"line":0'
post_check "hover builtin type" "$L/api/hover" \
  '{"source":"let x as Int be 1.","line":0,"col":9}' 200 \
  '"kind":"builtinType"' '64-bit signed integer.'
post_check "hover not found" "$L/api/hover" '{"source":"zzz.","line":0,"col":1}' 200 \
  '"found":false'

post_check "signature active 0" "$L/api/signature" \
  '{"source":"use Strings.\nlet x be Strings.split(\"a b\", \" \").","line":1,"col":26}' 200 \
  '"found":true' '"name":"split"' '"active_parameter":0'
post_check "signature active 1" "$L/api/signature" \
  '{"source":"use Strings.\nlet x be Strings.split(\"a b\", \" \").","line":1,"col":30}' 200 \
  '"active_parameter":1'
post_check "signature no call" "$L/api/signature" \
  '{"source":"let x be 1.","line":0,"col":6}' 200 '"found":false'

post_check "document symbols" "$L/api/symbols" \
  '{"source":"# doc\nfunction foo(a as Int) as Int\n  return a.\nend\nlet counter be 0.\ntype Point { x as Int }"}' 200 \
  '"name":"foo"' '"kind":"function"' '"line":1' '"col":9' \
  '"name":"counter"' '"kind":"variable"' '"name":"Point"' '"kind":"type"' \
  '"id":"<inline>##function#foo#0"'
post_check "symbols missing source" "$L/api/symbols" '{}' 422 '"code":"validation"'

post_check "definition local" "$L/api/definition" \
  '{"source":"function foo(a as Int) as Int\n  return a.\nend\nlet y be foo(1).","line":3,"col":10}' 200 \
  '"found":true' '"source":"<document>"' '"line":0' '"col":9'
post_check "definition stdlib" "$L/api/definition" \
  '{"source":"use Strings.\nlet x be Strings.split(\"a\", \"b\").","line":1,"col":18}' 200 \
  '"source":"lib/Strings.pooria"' '"kind":"function"'
post_check "definition prelude" "$L/api/definition" '{"source":"print(1).","line":0,"col":0}' 200 \
  '"found":true' '"kind":"prelude"' '"line":-1'
post_check "definition not found" "$L/api/definition" \
  '{"source":"qqq.","line":0,"col":1}' 200 '"found":false'

post_check "references" "$L/api/references" \
  '{"source":"print(1).\nprint(2).\n","line":0,"col":0}' 200 \
  '"word":"print"' '"count":2' '"line":1'
post_check "references none" "$L/api/references" \
  '{"source":"1 + 1.","line":0,"col":2}' 200 '"count":0'

post_check "rename ok" "$L/api/rename" \
  '{"source":"function f() as Int\n  let x as Int be 1.\n  return x.\nend","line":1,"col":6,"new_name":"y"}' 200 \
  '"ok":true' '"new_name":"y"' '"count":2' '"new_text":"y"'
post_check "rename prelude refused" "$L/api/rename" \
  '{"source":"print(1).\nprint(2).\n","line":0,"col":0,"new_name":"puts"}' 400 \
  '"code":"bad_request"' 'prelude'
post_check "rename digit name" "$L/api/rename" \
  '{"source":"print(1).","line":0,"col":0,"new_name":"9x"}' 400 \
  '"code":"bad_request"' 'identifier'
post_check "rename no word" "$L/api/rename" \
  '{"source":"1 + 1.","line":0,"col":2,"new_name":"x"}' 400 '"code":"bad_request"'

post_check "format canonical" "$L/api/format" \
  '{"source":"print(  1  ).\nlet  x  be  2."}' 200 \
  '"ok":true' '"print(1).' 'let x be 2.'
post_check "format syntax error" "$L/api/format" '{"source":"let x be = 1."}' 200 \
  '"ok":false' '"severity":"error"' '"line":0' '<source>'
post_check "format missing source" "$L/api/format" '{}' 422 '"code":"validation"'

post_check "code action add use" "$L/api/code_actions" \
  '{"source":"let x be Strings.upper(\"a\").","diagnostics":[{"message":"undefined name '"'"'Strings'"'"'","line":0,"col":11}]}' 200 \
  "\"title\":\"Add 'use Strings.'\"" "\"new_text\":\"use Strings.\\n\""
post_check "code action already imported" "$L/api/code_actions" \
  '{"source":"use Strings.\nlet x be Strings.upper(\"a\").","diagnostics":[{"message":"undefined name '"'"'Strings'"'"'"}]}' 200 \
  '"actions":[]'
post_check "code action no diagnostics" "$L/api/code_actions" \
  '{"source":"print(1).","diagnostics":[]}' 200 '"actions":[]'
post_check "code action bad diagnostics" "$L/api/code_actions" \
  '{"source":"print(1).","diagnostics":"x"}' 400 '"code":"bad_request"'
post_check "signature invalid v2 uri" "$L/api/signature" \
  '{"source":"print(1).","line":0,"col":0,"uri":123}' 422 '"code":"validation"'
post_check "code action invalid v2 documents" "$L/api/code_actions" \
  '{"source":"print(1).","documents":"x"}' 422 '"code":"validation"'

get_check "modules carry doc and line" "$L/api/modules" 200 '"doc"' '"line":'

post_check "create search program" "$L/api/programs" \
  '{"name":"lsp-prog","source":"function alpha() as Int\n  return 1.\nend"}' 201 '"id":1'
get_check "search stdlib" "$L/api/symbols/search?q=split" 200 \
  '"module":"Strings"' '"name":"split"'
get_check "search module" "$L/api/symbols/search?q=math" 200 '"kind":"module"' '"name":"Math"'
get_check "search program decl" "$L/api/symbols/search?q=alpha" 200 \
  '"source":"program:1"' '"name":"alpha"'
get_check "search missing q" "$L/api/symbols/search" 400 '"code":"bad_request"'

wait_or_kill "$SRV_L" 20

# --- phase S: the semantic engine (compiler AST + sema) --------------------
# Multi-file sync, cross-file definition/references/rename, stable symbol
# ids, LSP ranges, and version-keyed incremental analysis.
PORT_S=$((20280 + ($$ % 100)))
SRV_S=$(start_server "$PORT_S" "$TMP/s.db")
[ -n "$SRV_S" ] || { echo "api: FAIL could not start phase S server"; exit 1; }
S="http://127.0.0.1:$PORT_S"

# multi-file sources (single-quoted request bodies: shell leaves them
# verbatim; \" and \n are the JSON escapes the server parses)
# multi-file sources: request bodies are single-quoted (verbatim),
# with JSON escapes \" (embedded quote) and \n (newline) in values
SDOCS='[{"uri":"file:///w/a.pooria","text":"use \"b.pooria\".\nfunction run_it() as Text\n  return b.greet(\"hi\").\nend\n","version":1},{"uri":"file:///w/b.pooria","text":"function greet(n as Text) as Text\n  return \"hello \" + n.\nend\n","version":1}]'

post_check "sync documents" "$S/api/lsp/sync" \
  '{"root":"/w","documents":[{"uri":"file:///w/a.pooria","text":"use \"b.pooria\".\nfunction run_it() as Text\n  return b.greet(\"hi\").\nend\n","version":1},{"uri":"file:///w/b.pooria","text":"function greet(n as Text) as Text\n  return \"hello \" + n.\nend\n","version":1}]}' 200 \
  '"docs":2' '"file:///w/a.pooria":1' '"file:///w/b.pooria":1'

post_check "sync non-object json" "$S/api/lsp/sync" '[]' 400 \
  '"code":"bad_request"' 'request body must be a JSON object'
post_check "sync null json" "$S/api/lsp/sync" 'null' 400 \
  '"code":"bad_request"' 'request body must be a JSON object'
post_check "sync empty json body compatibility" "$S/api/lsp/sync" '' 200 \
  '"docs":2'
post_check "sync malformed documents" "$S/api/lsp/sync" '{"documents":"x"}' 422 \
  '"code":"validation"' 'documents must be a list'
post_check "sync malformed document" "$S/api/lsp/sync" '{"documents":[{}]}' 422 \
  '"code":"validation"' 'document uri is required'
post_check "sync malformed remove" "$S/api/lsp/sync" '{"remove":"x"}' 422 \
  '"code":"validation"' 'remove must be a list'
post_check "hover invalid uri type" "$S/api/hover" \
  '{"source":"print(1).","line":0,"col":0,"uri":123}' 422 '"code":"validation"'
post_check "hover invalid documents" "$S/api/hover" \
  '{"source":"print(1).","line":0,"col":0,"documents":"x"}' 422 '"code":"validation"'

# A document URI must never be able to write outside the native scratch
# directory. The target is unique to this test process and is checked
# explicitly, not merely inferred from the HTTP status.
ESCAPE="/tmp/pooria-api-test-escape-$$.pooria"
rm -f "$ESCAPE"
ESCAPE_BODY=$(printf '{"root":"","documents":[{"uri":"file:///../../tmp/pooria-api-test-escape-%s.pooria","text":"print(99).","version":1}]}' "$$")
post_check "semantic rejects traversal uri" "$S/api/lsp/sync" "$ESCAPE_BODY" 400 \
  '"code":"bad_request"' 'unsafe or too long document uri'
if [ ! -e "$ESCAPE" ]; then
  pass=$((pass+1))
else
  echo "FAIL semantic traversal uri wrote $ESCAPE"
  fail=$((fail+1))
fi
rm -f "$ESCAPE"

post_check "semantic cross-file definition" "$S/api/definition" \
  '{"source":"use \"b.pooria\".\nfunction run_it() as Text\n  return b.greet(\"hi\").\nend\n","uri":"file:///w/a.pooria","root":"/w","documents":[{"uri":"file:///w/a.pooria","text":"use \"b.pooria\".\nfunction run_it() as Text\n  return b.greet(\"hi\").\nend\n","version":1},{"uri":"file:///w/b.pooria","text":"function greet(n as Text) as Text\n  return \"hello \" + n.\nend\n","version":1}],"line":2,"col":12}' 200 \
  '"found":true' '"uri":"file:///w/b.pooria"' '"line":0' '"kind":"function"' \
  '"id":"file:///w/b.pooria##function#greet#0"' '"engine":"sema"' \
  '"signature":"greet(n as Text) as Text"' '"range"' '"file:///w/a.pooria":1'

post_check "semantic cross-file references" "$S/api/references" \
  '{"source":"function greet(n as Text) as Text\n  return \"hello \" + n.\nend\n","uri":"file:///w/b.pooria","root":"/w","documents":[{"uri":"file:///w/a.pooria","text":"use \"b.pooria\".\nfunction run_it() as Text\n  return b.greet(\"hi\").\nend\n","version":1},{"uri":"file:///w/b.pooria","text":"function greet(n as Text) as Text\n  return \"hello \" + n.\nend\n","version":1}],"line":0,"col":9}' 200 \
  '"count":2' '"file:///w/a.pooria"' '"file:///w/b.pooria"' '"is_decl":true' \
  '"is_decl":false' '"length":5'

post_check "semantic cross-file rename" "$S/api/rename" \
  '{"source":"function greet(n as Text) as Text\n  return \"hello \" + n.\nend\n","uri":"file:///w/b.pooria","root":"/w","documents":[{"uri":"file:///w/a.pooria","text":"use \"b.pooria\".\nfunction run_it() as Text\n  return b.greet(\"hi\").\nend\n","version":1},{"uri":"file:///w/b.pooria","text":"function greet(n as Text) as Text\n  return \"hello \" + n.\nend\n","version":1}],"line":0,"col":9,"new_name":"welcome"}' 200 \
  '"ok":true' '"count":2' '"new_text":"welcome"' '"uri":"file:///w/a.pooria"'
post_check "semantic hover type and id" "$S/api/hover" \
  '{"source":"function add(x as Int, y as Int) as Int\n  return x + y.\nend\nlet z as Int be add(1, 2).","line":3,"col":16}' 200 \
  '"found":true' '"signature":"add(x as Int, y as Int) as Int"' \
  '"type"' '"id":"<inline>##function#add#0"' '"occurrence_line":3' \
  '"end":{"col":12,"line":0}' '"analysis"'

post_check "semantic incremental cached" "$S/api/hover" \
  '{"source":"function add(x as Int, y as Int) as Int\n  return x + y.\nend\nlet z as Int be add(1, 2).","line":3,"col":16}' 200 \
  '"cached":true'

post_check "semantic change rebuilds" "$S/api/hover" \
  '{"source":"function sub(x as Int, y as Int) as Int\n  return x - y.\nend\nlet z as Int be sub(1, 2).","line":3,"col":16}' 200 \
  '"cached":false' '"signature":"sub(x as Int, y as Int) as Int"'

post_check "semantic references skip comments" "$S/api/references" \
  '{"source":"# print(0).\nprint(1).\nlet s be \"print\".","line":1,"col":0}' 200 \
  '"word":"print"' '"count":1'

post_check "semantic rename conflict refused" "$S/api/rename" \
  '{"source":"function f() as Int\n  let x as Int be 1.\n  let y as Int be 2.\n  return x + y.\nend","line":1,"col":6,"new_name":"y"}' 400 \
  '"code":"bad_request"' 'already declared'

post_check "semantic hover parameter" "$S/api/hover" \
  '{"source":"function f(a as Int) as Int\n  return a.\nend","line":1,"col":9}' 200 \
  '"found":true' '"kind":"parameter"' '"type":"Int"'

post_check "semantic symbols stable ids" "$S/api/symbols" \
  '{"source":"function f() as Int\n  return 1.\nend\nfunction f2() as Int\n  return 2.\nend"}' 200 \
  '"id":"<inline>##function#f#0"' '"id":"<inline>##function#f2#0"' \
  '"start":{"col":9,"line":0}' '"end":{"col":10,"line":0}'
post_check "symbols invalid optional position" "$S/api/symbols" \
  '{"source":"print(1).","line":"bad","col":0}' 422 '"code":"validation"'

post_check "semantic member hover stdlib" "$S/api/hover" \
  '{"source":"use Strings.\nlet x be Strings.split(\"a\", \"b\").","line":1,"col":18}' 200 \
  '"id":"std:Strings##function#split#0"' '"engine":"sema"'

# A sync of another document must invalidate an identical cached query.
# The entry document stays byte-identical; only b.pooria changes.
post_check "semantic cache workspace sync" "$S/api/lsp/sync" \
  '{"root":"/cache","documents":[{"uri":"file:///cache/a.pooria","text":"use \"b.pooria\".\nfunction run_it() as Text\n  return b.greet(\"hi\").\nend\n","version":1},{"uri":"file:///cache/b.pooria","text":"function greet(n as Text) as Text\n  return \"hello \" + n.\nend\n","version":1}]}' 200 \
  '"file:///cache/a.pooria":1' '"file:///cache/b.pooria":1'
post_check "semantic cache initial definition" "$S/api/definition" \
  '{"source":"use \"b.pooria\".\nfunction run_it() as Text\n  return b.greet(\"hi\").\nend\n","uri":"file:///cache/a.pooria","root":"/cache","line":2,"col":12}' 200 \
  '"found":true' '"cached":false' '"file:///cache/a.pooria":1'
post_check "semantic cache repeated definition" "$S/api/definition" \
  '{"source":"use \"b.pooria\".\nfunction run_it() as Text\n  return b.greet(\"hi\").\nend\n","uri":"file:///cache/a.pooria","root":"/cache","line":2,"col":12}' 200 \
  '"found":true' '"cached":true'
post_check "semantic cache target update" "$S/api/lsp/sync" \
  '{"documents":[{"uri":"file:///cache/b.pooria","text":"function welcome(n as Text) as Text\n  return \"hello \" + n.\nend\n","version":2}]}' 200 \
  '"file:///cache/b.pooria":2'
post_check "semantic cache invalidated by sync" "$S/api/definition" \
  '{"source":"use \"b.pooria\".\nfunction run_it() as Text\n  return b.greet(\"hi\").\nend\n","uri":"file:///cache/a.pooria","root":"/cache","line":2,"col":12}' 200 \
  '"found":false' '"cached":false'

wait_or_kill "$SRV_S" 20

# --- phase B: language -> API -> database through client.pooria + demo --------
PORT_B=$((19980 + ($$ % 100)))
SRV_B=$(start_server "$PORT_B" "$TMP/b.db")
[ -n "$SRV_B" ] || { echo "api: FAIL could not start phase B server"; exit 1; }
demo_out=$(POR_API_BASE="http://127.0.0.1:$PORT_B" $POR api/demo.pooria 2>"$TMP/demo.err")
demo_status=$?
want=$(printf 'health up\nversion 0.1.0\nsaved 1\nlisted 1\ngot hello\ncheck good true\ncheck bad false\nrun exit 0\nrun out hello from the api\nupdated 200\nrerun out hello again\nruns 2\ndeleted 204\nafter 404')
if [ "$demo_status" != 0 ]; then
  echo "FAIL demo: status $demo_status"; head -8 "$TMP/demo.err"; fail=$((fail+1))
elif [ "$demo_out" = "$want" ]; then
  pass=$((pass+1))
else
  echo "FAIL demo transcript"
  echo "  want: $(printf '%q' "$want")"
  echo "  got:  $(printf '%q' "$demo_out")"
  fail=$((fail+1))
fi
wait_or_kill "$SRV_B" 20

# --- phase D: disabled compiler endpoints (POR_API_DISABLE_EXEC=1) ---------
PORT_D=$((20080 + ($$ % 100)))
SRV_D=$(start_server "$PORT_D" "$TMP/d.db" POR_API_DISABLE_EXEC=1)
[ -n "$SRV_D" ] || { echo "api: FAIL could not start phase D server"; exit 1; }
D="http://127.0.0.1:$PORT_D"
get_check "disabled health" "$D/api/health" 200 '"status":"up"'
get_check "disabled version" "$D/api/version" 200 '"language":"pooria"'
post_check "disabled check" "$D/api/check" '{"source":"print(1)."}' 501 \
  '"code":"unsupported"'
get_check "disabled modules" "$D/api/modules" 501 '"code":"unsupported"'
post_check "disabled create" "$D/api/programs" '{"name":"p","source":"print(1)."}' 201 '"id":1'
post_check "disabled run" "$D/api/programs/1/run" '{}' 501 '"code":"unsupported"'
# The analysis-only endpoints keep working without exec: keywords and
# document-local analysis need no compiler; stdlib lookups degrade.
get_check "disabled capabilities" "$D/api/capabilities" 200 '"features"'
post_check "disabled completion" "$D/api/completion" \
  '{"source":"whi","line":0,"col":3}' 200 '"label":"while"'
post_check "disabled symbols" "$D/api/symbols" \
  '{"source":"function f() as Int\n  return 1.\nend"}' 200 '"name":"f"'
post_check "disabled format" "$D/api/format" '{"source":"print(1)."}' 501 '"code":"unsupported"'
get_check "disabled search" "$D/api/symbols/search?q=f" 200 '"results"'
wait_or_kill "$SRV_D" 20

echo "api: $pass passed, $fail failed"
[ "$fail" = 0 ]
