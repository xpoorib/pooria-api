#!/usr/bin/env bash
# POORIA ecosystem tests: standard library modules (Async, Crypto, JSON,
# Database, Network, Web, UI, System), the App framework and the SDK
# commands (doctor/docs/lint/db/serve/dev/clean). Runs through the real
# `por` binary.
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

# wait_port PORT [tries]: wait until something listens on 127.0.0.1:PORT.
# Opening and closing a TCP connection does not count as an HTTP request.
wait_port() {
  local port="$1" tries="${2:-150}" i=0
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

# wait_or_kill PID [tries]: give the process time to exit on its own, then
# kill it so a failed client can never hang the suite.
wait_or_kill() {
  local pid="$1" tries="${2:-100}" i=0
  while kill -0 "$pid" 2>/dev/null && [ "$i" -lt "$tries" ]; do
    sleep 0.1
    i=$((i+1))
  done
  if kill -0 "$pid" 2>/dev/null; then kill "$pid" 2>/dev/null; fi
  wait "$pid" 2>/dev/null
}

# --- Async -----------------------------------------------------------------
cat > "$TMP/async.pooria" <<'EOF'
use Async.
function w0() as Int
  Async.sleep(5).
  return 42.
end
function w1() as Int
  Async.sleep(1).
  return 10.
end
let a be Async.spawn(w0).
let b be Async.spawn(w1).
let x as Int be Async.await(a).
let y as Int be Async.await(b).
print(x + y).
let ch be Async.channel(2).
Async.send(ch, "ping").
print(Async.recv(ch)).
Async.close(ch).
print(Async.channel_closed(ch)).
let st be Async.stats().
print(st.failed).
let xs be Async.all([w0, w1]).
print(xs).
EOF
check "async spawn/await/channel" 0 "$(printf '52\nping\ntrue\n0\n[42, 10]')" $POR run "$TMP/async.pooria"


# --- Crypto ----------------------------------------------------------------
cat > "$TMP/crypto.pooria" <<'EOF'
use Crypto.
print(Crypto.sha256("abc")).
print(len(Crypto.hmac_sha256("key", "data"))).
let h be Crypto.hash_password_with("s3cret", 10000, 16).
print(Crypto.verify_password("s3cret", h)).
print(Crypto.verify_password("wrong", h)).
print(Crypto.constant_time_equal("ab", "ab")).
print(Crypto.constant_time_equal("ab", "ac")).
let key be Crypto.new_key().
let nonce be Crypto.new_nonce().
let sealed be Crypto.aes_encrypt(key, nonce, "hello world", "aad").
print(Crypto.aes_decrypt(key, nonce, to_text(sealed["ciphertext"]), to_text(sealed["tag"]), "aad")).
print(len(Crypto.token(16)) >= 22).
print(len(Crypto.base64_decode(Crypto.base64_encode("roundtrip"))) > 0).
EOF
check "crypto hashes/pbkdf2/aead/token" 0 "$(printf 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n64\ntrue\nfalse\ntrue\nfalse\nhello world\ntrue\ntrue')" $POR run "$TMP/crypto.pooria"

# --- JSON ------------------------------------------------------------------
cat > "$TMP/json.pooria" <<'EOF'
use JSON.
let v be JSON.decode("[1, 2, true, null]").
print(JSON.encode(v)).
print(JSON.is_valid("{bad")).
print(JSON.decode_or("{bad", "fallback")).
print(JSON.encode({"a": "x", "b": 7})).
print(JSON.is_valid("{\"a\": 1}")).
EOF
check "json module" 0 "$(printf '[1,2,true,null]\nfalse\nfallback\n{"a":"x","b":7}\ntrue')" $POR run "$TMP/json.pooria"

# --- Database --------------------------------------------------------------
cat > "$TMP/db.pooria" <<'EOF'
use Database.
let c be Database.open(":memory:").
Database.exec_simple(c, "CREATE TABLE users(id INTEGER PRIMARY KEY, name TEXT, age INTEGER)").
let r be Database.exec(c, "INSERT INTO users(name, age) VALUES (?, ?)", ["ada", 36]).
print(r.last_id).
Database.exec(c, "INSERT INTO users(name, age) VALUES (?, ?)", ["bob", 41]).
let rows be Database.query(c, "SELECT name FROM users WHERE age > ? ORDER BY age", [40]).
let r0 as Map[Any, Any] be rows[0].
print(r0["name"]).
print(Database.query_int(c, "SELECT COUNT(*) AS n FROM users", [], "n", 0)).
Database.transaction(c, function() as Any
  Database.exec(c, "DELETE FROM users WHERE name = ?", ["bob"]).
  return 0.
end).
print(Database.query_int(c, "SELECT COUNT(*) AS n FROM users", [], "n", 0)).
let o be Database.migrate(c, [{"version": 1, "name": "m1", "sql": "CREATE TABLE t1(a INTEGER)"}]).
print(o.applied).
let o2 be Database.migrate(c, [{"version": 1, "name": "m1", "sql": "CREATE TABLE t1(a INTEGER)"}]).
print(o2.applied).
print(Database.table_exists(c, "users")).
Database.close(c).
EOF
check "database module" 0 "$(printf '1\nbob\n2\n1\n1\n0\ntrue')" $POR run "$TMP/db.pooria"

# --- Network (TCP loopback, two processes) -----------------------------------
cat > "$TMP/netserv.pooria" <<'EOF'
use Network.
let l be Network.tcp_listen("127.0.0.1", 19321).
# Loop: readiness probes (connect+close, no data) are accepted and skipped.
let done be false.
while not done do
  let a be Network.accept(l, 10000).
  if type_of(a) == "Nil" then
    set done to true.
  else
    let h as Int be a.
    let r be Network.recv(h, 64, 2000).
    if to_text(r.kind) == "data" then
      print(to_text(r.data)).
      Network.send(h, "pong").
      set done to true.
    end
    Network.close(h).
  end
end
Network.close(l).
EOF
cat > "$TMP/netcli.pooria" <<'EOF'
use Network.
let c be Network.tcp_connect("127.0.0.1", 19321).
Network.send(c, "ping").
let r be Network.recv(c, 64, 2000).
print(to_text(r.data)).
Network.close(c).
EOF
$POR run "$TMP/netserv.pooria" > "$TMP/netserv.log" 2>&1 &
NSPID=$!
wait_port 19321 150
netout=$($POR run "$TMP/netcli.pooria" 2>&1); netst=$?
wait_or_kill $NSPID 50
servout=$(cat "$TMP/netserv.log")
if [ "$netst" = 0 ] && [ "$netout" = "pong" ] && [ "$servout" = "ping" ]; then
  pass=$((pass+1))
else
  echo "FAIL network tcp roundtrip: client='$netout' server='$servout'"; fail=$((fail+1))
fi

# --- Web client/server over loopback (server process + client process) ------
cat > "$TMP/webserver.pooria" <<'EOF'
use Web.
let app be Web.router().
Web.add_middleware(app, Web.cors("*")).
Web.add_middleware(app, Web.security_headers()).
Web.get_route(app, "/hello/:name", function(req as WebRequest) as Any
  return {"hi": req.params["name"]}.
end).
Web.post_route(app, "/echo", function(req as WebRequest) as Any
  return {"echo": Web.json_request(req)}.
end).
Web.get_route(app, "/boom", function(req as WebRequest) as Any
  raise "kaboom".
  return "".
end).
Web.on_error(app, function(e as Error, req as WebRequest) as WebResponse
  return Web.json(500, {"error": e.message}).
end).
let opts be Web.default_options().
set opts.request_log to false.
let n be Web.listen_opts(app, "127.0.0.1", 19322, opts, 4).
print("served " + to_text(n)).
EOF
cat > "$TMP/webclient.pooria" <<'EOF'
use Web.
use JSON.
let g1 be Web.get("http://127.0.0.1:19322/hello/world").
print(g1.status).
print(g1.body).
let p1 be Web.post_json("http://127.0.0.1:19322/echo", {"a": 1}).
print(p1.status).
let g2 be Web.get("http://127.0.0.1:19322/nope").
print(g2.status).
let g3 be Web.get("http://127.0.0.1:19322/boom").
print(g3.status).
print(Web.header_value(g3.headers, "X-Frame-Options")).
EOF
$POR run "$TMP/webserver.pooria" > "$TMP/webserver.log" 2>&1 &
WPID=$!
wait_port 19322 150
out=$($POR run "$TMP/webclient.pooria" 2>&1); st=$?
wait_or_kill $WPID 100
if [ "$st" != 0 ]; then
  echo "FAIL web client: status $st"; echo "$out" | head -8; fail=$((fail+1))
else
  want=$(printf '200\n{"hi":"world"}\n200\n404\n500\nDENY')
  if [ "$out" = "$want" ]; then pass=$((pass+1)); else
    echo "FAIL web client/server values"; echo "  want: $(printf '%q' "$want")"; echo "  got:  $(printf '%q' "$out")"; fail=$((fail+1))
  fi
fi
if grep -q "served 4" "$TMP/webserver.log"; then pass=$((pass+1)); else
  echo "FAIL web server request count: $(head -3 "$TMP/webserver.log")"; fail=$((fail+1)); fi


# --- UI --------------------------------------------------------------------
cat > "$TMP/ui.pooria" <<'EOF'
use UI.
let ui be UI.create("t").
let panel be UI.box(ui, 0, {"border": true, "pad": 1, "id": "main"}).
let b1 be UI.text(ui, panel, "Hello UI").
let inp be UI.input(ui, panel, "", {"placeholder": "name", "id": "name"}).
let row be UI.box(ui, panel, {"horizontal": true}).
let btn be UI.button_opts(ui, row, "OK", {"action": "ok", "id": "ok"}).
UI.set_value(ui, inp, "value", "ada").
print(UI.get(ui, inp, "value")).
print(UI.find(ui, "ok") == btn).
UI.focus(ui, btn).
print(UI.focused(ui) == btn).
let snap be UI.snapshot(ui, 40).
print(type_of(snap)).
print(UI.modal_depth(ui)).
UI.modal_push(ui, "Confirm").
print(UI.modal_depth(ui)).
UI.modal_pop(ui).
print(UI.modal_depth(ui)).
let rendered be UI.render_to(ui, "/tmp/pooria_ui_render.txt").
print(len(rendered) > 0).
UI.close(ui).
EOF
check "ui toolkit core" 0 "$(printf 'ada\ntrue\ntrue\nText\n0\n1\n0\ntrue')" $POR run "$TMP/ui.pooria"

# --- System ----------------------------------------------------------------
cat > "$TMP/sys.pooria" <<'EOF'
use System.
let r be System.exec(["echo", "hi"]).
print(r.code).
print(System.platform()).
print(System.has_env("PATH")).
System.set_env("POORIA_TEST_ENV", "42").
print(System.env_or("POORIA_TEST_ENV", "none")).
print(System.env_or("POORIA_MISSING_ENV", "none")).
EOF
out=$($POR run "$TMP/sys.pooria" 2>&1); st=$?
if [ "$st" = 0 ] && [ "$(printf '%s\n' "$out" | sed -n 1p)" = 0 ] &&
   printf '%s\n' "$out" | sed -n 2p | grep -Eq '^(linux|macos|windows|bsd|posix)$' &&
   [ "$(printf '%s\n' "$out" | sed -n 3p)" = true ] &&
   [ "$(printf '%s\n' "$out" | sed -n 4p)" = 42 ] &&
   [ "$(printf '%s\n' "$out" | sed -n 5p)" = none ]; then
  pass=$((pass+1))
else
  echo "FAIL system module values: $out"; fail=$((fail+1))
fi

# --- App framework -----------------------------------------------------------
cat > "$TMP/framework.pooria" <<'EOF'
use App.
use Web.
use Strings.
use Time.
let cfg be App.default_config().
set cfg.database to ":memory:".
set cfg.secret to "framework-test-secret-0123456789".
let app be App.create("test", cfg).
App.run_migrations(app.db, [
  App.migration(1, "users", "CREATE TABLE users(id INTEGER PRIMARY KEY, email TEXT UNIQUE NOT NULL, name TEXT NOT NULL, password_hash TEXT NOT NULL)"),
  App.migration(2, "notes", "CREATE TABLE notes(id INTEGER PRIMARY KEY, user_id INTEGER NOT NULL, text TEXT NOT NULL)")
]).
let users be App.model(app.db, "users", ["email", "name", "password_hash"]).
App.app_use(app, App.json_errors()).
App.app_use(app, App.security_mw()).
App.app_use(app, App.session_middleware(app)).

App.post(app, "/signup", function(ctx as Map[Any, Any]) as Any
  let d be App.ctx_json(ctx).
  App.validate_or_fail(d, {"email": ["required", "email"], "name": ["required"], "password": ["required", "minlen:8"]}).
  let id be App.model_create(users, {"email": to_text(d["email"]), "name": to_text(d["name"]), "password_hash": App.hash_password(to_text(d["password"]))}).
  let tok be App.issue_token(app.config.secret, to_text(id), 60000).
  return Web.json(201, {"id": id, "token": tok}).
end).
App.get(app, "/me", function(ctx as Map[Any, Any]) as Any
  let auth be App.ctx_header(ctx, "authorization").
  if not Strings.starts_with(auth, "Bearer ") then
    App.fail("unauthorized", "no token").
  end
  let sub be App.verify_token(app.config.secret, Strings.slice(auth, 7, Strings.length(auth))).
  if Strings.length(sub) == 0 then
    App.fail("unauthorized", "bad token").
  end
  let u be App.model_find(users, to_int(sub)).
  let um as Map[Any, Any] be u.
  return {"id": um["id"], "name": um["name"]}.
end).
App.get(app, "/items/:id", function(ctx as Map[Any, Any]) as Any
  let id be to_int(App.ctx_param(ctx, "id")).
  if id > 10 then
    App.fail("not_found", "no item").
  end
  return {"id": id}.
end).
App.get(app, "/q", function(ctx as Map[Any, Any]) as Any
  return {"x": App.ctx_query_get(ctx, "x", "default")}.
end).

let r1 be App.app_handle(app, "POST", "/signup", {"Content-Type": "application/json"}, "{\"email\":\"e\",\"name\":\"n\",\"password\":\"12345678\"}").
print(r1["status"]).
let r2 be App.app_handle(app, "POST", "/signup", {"Content-Type": "application/json"}, "{\"email\":\"ada@example.com\",\"name\":\"Ada\",\"password\":\"12345678\"}").
print(r2["status"]).
let b2 be App.decode_body(r2).
let tok be to_text(b2["token"]).
let r3 be App.app_handle(app, "GET", "/me", {"Authorization": "Bearer " + tok}, "").
print(r3["status"]).
let r4 be App.app_handle(app, "GET", "/me", {}, "").
print(r4["status"]).
let r5 be App.app_handle(app, "GET", "/items/5", {}, "").
print(r5["status"]).
let r6 be App.app_handle(app, "GET", "/items/50", {}, "").
print(r6["status"]).
let r7 be App.app_handle(app, "GET", "/q?x=42", {}, "").
print(r7["body"]).
let r8 be App.app_handle(app, "GET", "/missing", {}, "").
print(r8["status"]).
print(App.bool_text(len(App.validate({"a": ""}, {"a": ["required"]})) > 0)).
print(App.bool_text(len(App.validate({"a": "ok"}, {"a": ["required", "minlen:1"]})) == 0)).
let sid be App.session_create(app.sessions, {"u": "ada"}).
let sd be App.session_data(app.sessions, sid).
print(sd["u"]).
let cookie be App.sign_session(app.config.secret, sid, Time.now() + 60000).
print(App.bool_text(App.verify_session(app.config.secret, cookie) == sid)).
print(App.bool_text(App.verify_session(app.config.secret, cookie + "0") == "")).
App.session_destroy(app.sessions, sid).
print(App.bool_text(type_of(App.session_lookup(app.sessions, sid)) == "Nil")).
App.app_close(app).
EOF
out=$($POR run "$TMP/framework.pooria" 2>&1); st=$?
if [ "$st" != 0 ]; then
  echo "FAIL app framework: status $st"; echo "$out" | head -8; fail=$((fail+1))
else
  want=$(printf '422\n201\n200\n401\n200\n404\n{"x":"42"}\n404\ntrue\ntrue\nada\ntrue\ntrue\ntrue')
  if [ "$out" = "$want" ]; then pass=$((pass+1)); else
    echo "FAIL app framework values"; echo "  want: $(printf '%q' "$want")"; echo "  got:  $(printf '%q' "$out")"; fail=$((fail+1))
  fi
fi

# --- SDK: doctor -----------------------------------------------------------
contains "sdk doctor" 0 "all checks passed" $POR doctor
contains "sdk doctor compiler" 0 "pooria" $POR doctor

# --- SDK: docs -------------------------------------------------------------
$POR docs lib/Web.pooria -o "$TMP/docs" >/dev/null 2>&1
if [ -f "$TMP/docs/Web.md" ] && grep -q '### `router`' "$TMP/docs/Web.md"; then
  pass=$((pass+1))
else
  echo "FAIL sdk docs: missing $TMP/docs/Web.md or router entry"; fail=$((fail+1))
fi
contains "sdk docs json" 0 '"module": "Crypto"' $POR docs lib/Crypto.pooria --json

# --- SDK: lint -------------------------------------------------------------
printf 'let x be 1.   \n' > "$TMP/badstyle.pooria"
contains "sdk lint finds trailing whitespace" 1 "trailing whitespace" $POR lint "$TMP/badstyle.pooria"
check "sdk lint clean file" 0 "lint: no issues found" $POR lint lib/Async.pooria

# --- SDK: db CLI -----------------------------------------------------------
check "sdk db create" 0 "created $TMP/cli.db" $POR db create "$TMP/cli.db"
$POR db exec "$TMP/cli.db" "CREATE TABLE logs(id INTEGER PRIMARY KEY, msg TEXT)" >/dev/null
check "sdk db exec" 0 "changes=1 last_id=1" $POR db exec "$TMP/cli.db" "INSERT INTO logs(msg) VALUES ('hello')"
$POR db exec "$TMP/cli.db" "CREATE TABLE items(id INTEGER PRIMARY KEY, name TEXT)" >/dev/null
$POR db exec "$TMP/cli.db" "INSERT INTO items(name) VALUES ('pen')" >/dev/null
check "sdk db query" 0 "$(printf 'id\tname\n1\tpen')" $POR db query "$TMP/cli.db" "SELECT id, name FROM items"
contains "sdk db status" 0 "items" $POR db status "$TMP/cli.db"
check "sdk db tables" 0 "$(printf 'name\n_pooria_migrations\nitems\nlogs')" $POR db tables "$TMP/cli.db"
cat > "$TMP/m.sql" <<'EOF'
-- @migration 1 first
CREATE TABLE m1(a INTEGER);
-- @migration 2 second
CREATE TABLE m2(b TEXT);
EOF
check "sdk db migrate" 0 "$(printf 'applied migration 1 (first)\napplied migration 2 (second)\n2 migration(s) applied')" $POR db migrate "$TMP/cli.db" "$TMP/m.sql"
check "sdk db migrate idempotent" 0 "0 migration(s) applied" $POR db migrate "$TMP/cli.db" "$TMP/m.sql"
contains "sdk db status migration version" 0 "migration version: 2" $POR db status "$TMP/cli.db"

# --- SDK: serve (static) ----------------------------------------------------
mkdir -p "$TMP/site/sub"
printf '<h1>home</h1>' > "$TMP/site/index.html"
printf 'body{}' > "$TMP/site/style.css"
printf '{"k":1}' > "$TMP/site/sub/data.json"
PORT=$((18500 + ($$ % 500)))
$POR serve "$TMP/site" --port "$PORT" > "$TMP/serve.log" 2>&1 &
SERVE_PID=$!
wait_port "$PORT" 150
if curl -s -o "$TMP/body1" -w '%{http_code}' "http://127.0.0.1:$PORT/" | grep -q 200 &&
   grep -q 'home' "$TMP/body1"; then pass=$((pass+1)); else
  echo "FAIL sdk serve: GET /"; cat "$TMP/serve.log"; fail=$((fail+1)); fi
code=$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$PORT/style.css")
if [ "$code" = 200 ]; then pass=$((pass+1)); else echo "FAIL sdk serve css: $code"; fail=$((fail+1)); fi
code=$(curl -s -o /dev/null -w '%{http_code}' --path-as-is "http://127.0.0.1:$PORT/../../etc/passwd")
if [ "$code" = 403 ]; then pass=$((pass+1)); else echo "FAIL sdk serve traversal: $code"; fail=$((fail+1)); fi
code=$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$PORT/missing")
if [ "$code" = 404 ]; then pass=$((pass+1)); else echo "FAIL sdk serve 404: $code"; fail=$((fail+1)); fi
code=$(curl -s -o /dev/null -w '%{http_code}' -X POST "http://127.0.0.1:$PORT/")
if [ "$code" = 405 ]; then pass=$((pass+1)); else echo "FAIL sdk serve 405: $code"; fail=$((fail+1)); fi
wait_or_kill $SERVE_PID 5

# --- SDK: init + dev ---------------------------------------------------------
mkdir -p "$TMP/proj"
$POR init "$TMP/proj/app" >/dev/null
check "sdk dev runs project entry" 0 "Hello, POORIA!" bash -c "cd '$TMP/proj/app' && '$ROOTDIR/$POR' dev"
contains "sdk check project entry" 0 "OK" bash -c "cd '$TMP/proj/app' && '$ROOTDIR/$POR' check src/main.pooria"
check "sdk dev unknown option" 2 "" $POR dev --bogus
check "sdk clean no artifacts" 0 "nothing to clean" bash -c "cd '$TMP/proj/app' && '$ROOTDIR/$POR' clean"

# --- por test: ecosystem *_test.pooria suites -----------------------------------
out=$($POR test tests 2>&1)
status=$?
if [ "$status" = 0 ] && echo "$out" | grep -qE "[0-9]+ passed, 0 failed"; then
  pass=$((pass+1))
else
  echo "FAIL por test tests: status $status"
  echo "$out" | tail -12
  fail=$((fail+1))
fi

# --- GC stress: every native suite must give identical results with the
# collector running before every allocation (POR_GC_STRESS=1). This is how
# the unrooted row-value use-after-free in db_ext.c was found: under stress
# a DB row's value was reclaimed before the key string's allocation. -------
out=$(POR_GC_STRESS=1 $POR test tests 2>&1)
status=$?
if [ "$status" = 0 ] && echo "$out" | grep -qE "[0-9]+ passed, 0 failed"; then
  pass=$((pass+1))
else
  echo "FAIL por test tests under POR_GC_STRESS=1: status $status"
  echo "$out" | tail -12
  fail=$((fail+1))
fi

# --- temp helper cleanup check ------------------------------------------------
if grep -q "web_poll_local" lib/Web.pooria; then
  echo "FAIL temp helper web_poll_local still in lib/Web.pooria"; fail=$((fail+1))
else
  pass=$((pass+1))
fi

echo ""
echo "stdlib: $pass passed, $fail failed"
[ "$fail" = 0 ]
