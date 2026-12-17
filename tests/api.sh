#!/usr/bin/env bash
# POORIA Language API tests (api/): the envelope protocol over real
# HTTP, CRUD + compiler jobs, the language->API->database chain driven
# through client.por/demo.por, persistence across a restart and the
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

# start_server PORT DB [extra env...] — launches api/server.por and
# waits until it accepts connections. Echoes the PID.
start_server() {
  local port="$1" db="$2"; shift 2
  env "$@" POR_API_PORT="$port" POR_API_DB="$db" \
      POR_API_POR="$ROOTDIR/$POR" "$POR" api/server.por \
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
contains "api check envelope" 0 "OK" $POR check api/envelope.por
contains "api check server" 0 "OK" $POR check api/server.por
contains "api check client" 0 "OK" $POR check api/client.por
contains "api check demo" 0 "OK" $POR check api/demo.por

# --- phase A: envelope protocol over real HTTP ------------------------------
PORT_A=$((19780 + ($$ % 100)))
SRV_A=$(start_server "$PORT_A" "$TMP/a.db")
[ -n "$SRV_A" ] || { echo "api: FAIL could not start phase A server"; exit 1; }
A="http://127.0.0.1:$PORT_A"

get_check "health" "$A/api/health" 200 '"ok":true' '"status":"up"'
get_check "version" "$A/api/version" 200 '"language":"pooria"' '"version":"0.1.0"'
modules_body=$(curl -s "$A/api/modules")
modules_n=$(printf '%s' "$modules_body" | grep -o '"source":"lib/' | wc -l | tr -d '[:space:]')
if [ "$modules_n" = 16 ]; then pass=$((pass+1)); else
  echo "FAIL modules: $modules_n modules, want 16"; fail=$((fail+1)); fi
case "$modules_body" in
  *'"signature":"function status_of'*'"name":"status_of"'*) pass=$((pass+1)) ;;
  *) echo "FAIL modules: missing App.status_of entry"; fail=$((fail+1)) ;;
esac

post_check "create missing source" "$A/api/programs" '{"name":"x"}' 422 '"code":"validation"'
post_check "create bad json" "$A/api/programs" '{bad json' 400 '"code":"bad_request"'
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

# --- phase B: language -> API -> database through client.por + demo --------
PORT_B=$((19980 + ($$ % 100)))
SRV_B=$(start_server "$PORT_B" "$TMP/b.db")
[ -n "$SRV_B" ] || { echo "api: FAIL could not start phase B server"; exit 1; }
demo_out=$(POR_API_BASE="http://127.0.0.1:$PORT_B" $POR api/demo.por 2>"$TMP/demo.err")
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
wait_or_kill "$SRV_D" 20

echo "api: $pass passed, $fail failed"
[ "$fail" = 0 ]
