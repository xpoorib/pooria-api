# App framework tests — run with:  por test tests
use App.
use Web.
use Strings.
use Time.

function expect(cond as Bool, msg as Text) as Void
  if not cond then
    raise "assertion failed: " + msg.
  end
end

# --- validation --------------------------------------------------------------
let e1 be App.validate({"email": "nope", "age": "abc"}, {"email": ["required", "email"], "age": ["required", "int"]}).
expect(len(e1) == 2, "two validation errors").
let ok_rules be {"email": ["required", "email"], "age": ["required", "int", "min:18"]}.
let e2 be App.validate({"email": "a@b.co", "age": 42}, ok_rules).
expect(len(e2) == 0, "valid input passes").
let e3 be App.validate({"name": "x"}, {"name": ["required", "minlen:3"]}).
let e3b be App.validate({"name": "xyz"}, {"name": ["required", "minlen:3"]}).
expect(len(e3b) == 0, "minlen exact passes").
expect(len(e3) == 1, "minlen fails").
let e4 be App.validate({"role": "admin"}, {"role": ["oneof:user|admin"]}).
expect(len(e4) == 0, "oneof passes").
let e5 be App.validate({"role": "root"}, {"role": ["oneof:user|admin"]}).
expect(len(e5) == 1, "oneof rejects").
let e6 be App.validate({}, {"name": ["required"]}).
expect(len(e6) == 1, "required rejects missing").
expect(App.status_of("validation") == 422, "status validation").
expect(App.status_of("unauthorized") == 401, "status unauthorized").
expect(App.status_of("not_found") == 404, "status not_found").
expect(App.status_of("weird") == 500, "status unknown -> 500").
expect(App.bool_text(true) == "true" and App.bool_text(false) == "false", "bool_text").

# --- crypto helpers ----------------------------------------------------------
let hp be App.hash_password("s3cret-pass").
expect(App.verify_password("s3cret-pass", hp), "hash_password roundtrip").
expect(not App.verify_password("wrong", hp), "wrong password rejected").

let tok be App.issue_token("secret-123", "user-7", 60000).
expect(App.verify_token("secret-123", tok) == "user-7", "token subject").
expect(App.verify_token("other-secret", tok) == "", "token wrong secret").
expect(App.verify_token("secret-123", tok + "x") == "", "token tampered").
let expired be App.issue_token("secret-123", "user-7", -1000).
expect(App.verify_token("secret-123", expired) == "", "token expired").

# --- sessions ----------------------------------------------------------------
let store be App.new_session_store().
let sid be App.session_create(store, {"user": "ada", "role": "admin"}).
let sd be App.session_data(store, sid).
expect(to_text(sd["user"]) == "ada", "session data").
let cookie be App.sign_session("sec", sid, Time.now() + 60000).
expect(App.verify_session("sec", cookie) == sid, "session cookie valid").
expect(App.verify_session("sec2", cookie) == "", "session cookie wrong secret").
expect(App.verify_session("sec", cookie + "00") == "", "session cookie tampered").
let old be App.sign_session("sec", sid, Time.now() - 10).
expect(App.verify_session("sec", old) == "", "session cookie expired").
App.session_destroy(store, sid).
expect(type_of(App.session_lookup(store, sid)) == "Nil", "destroyed session gone").
let s2 be App.session_create(store, {"a": 1}).
expect(App.session_gc(store) == 0, "gc keeps live session").
App.session_destroy(store, s2).

# --- app end-to-end via app_handle -------------------------------------------
let cfg be App.default_config().
set cfg.database to ":memory:".
set cfg.secret to "framework-test-secret".
let app be App.create("t", cfg).
expect(app.db != 0, "db opened").
App.run_migrations(app.db, [
  App.migration(1, "users", "CREATE TABLE users(id INTEGER PRIMARY KEY, " +
                "email TEXT UNIQUE NOT NULL, password_hash TEXT NOT NULL)")
]).
let users be App.model(app.db, "users", ["email", "password_hash"]).
App.app_use(app, App.json_errors()).
App.app_use(app, App.security_mw()).
App.app_use(app, App.session_middleware(app)).
App.app_use(app, App.request_id()).

App.post(app, "/login", function(ctx as Map[Any, Any]) as Any
  let d be App.ctx_json(ctx).
  App.validate_or_fail(d, {"email": ["required", "email"], "password": ["required", "minlen:6"]}).
  let row be {"email": to_text(d["email"]), "password_hash": App.hash_password(to_text(d["password"]))}.
  let id be App.model_create(users, row).
  let sid2 be App.session_create(app.sessions, {"uid": to_text(id)}).
  let resp be Web.json(201, {"id": id}).
  return App.set_session_cookie(app, resp, sid2, 600).
end).
App.get(app, "/whoami", function(ctx as Map[Any, Any]) as Any
  let sid3 be App.ctx_param(ctx, "session_id").
  if Strings.length(sid3) == 0 then
    App.fail("unauthorized", "not signed in").
  end
  let data be App.session_data(app.sessions, sid3).
  return {"uid": data["uid"]}.
end).
App.get(app, "/fail", function(ctx as Map[Any, Any]) as Any
  App.fail("conflict", "nope").
  return "".
end).
App.get(app, "/list", function(ctx as Map[Any, Any]) as Any
  return [1, 2, 3].
end).

let jh be {"Content-Type": "application/json"}.
let bad_json be "{\"email\":\"bad\",\"password\":\"123\"}".
let r1 be App.app_handle(app, "POST", "/login", jh, bad_json).
expect(to_int(to_text(r1["status"])) == 422, "login validation 422").
let good_json be "{\"email\":\"ada@example.com\",\"password\":\"hunter22\"}".
let r2 be App.app_handle(app, "POST", "/login", jh, good_json).
expect(to_int(to_text(r2["status"])) == 201, "login 201").
let h2 as Map[Any, Any] be r2["headers"].
expect(Web.has_key(h2, "Set-Cookie"), "cookie set").
expect(Web.has_key(h2, "X-Request-Id"), "request id header").
expect(Web.header_value(h2, "X-Frame-Options") == "DENY", "security header present").
let ck be to_text(h2["Set-Cookie"]).
let eq be Strings.find(ck, "=").
let semi be Strings.find(ck, ";").
let cval be Strings.slice(ck, eq + 1, semi).
let r3 be App.app_handle(app, "GET", "/whoami", {"Cookie": app.sessions.cookie_name + "=" + cval}, "").
expect(to_int(to_text(r3["status"])) == 200, "whoami 200").
expect(Strings.contains(to_text(r3["body"]), "1"), "whoami body has uid").
let r4 be App.app_handle(app, "GET", "/whoami", {}, "").
expect(to_int(to_text(r4["status"])) == 401, "whoami 401 without cookie").
let r5 be App.app_handle(app, "GET", "/fail", {}, "").
expect(to_int(to_text(r5["status"])) == 409, "conflict 409").
let h5 as Map[Any, Any] be r5["headers"].
expect(Web.header_value(h5, "X-Frame-Options") == "DENY", "security header on error response").
let r6 be App.app_handle(app, "GET", "/list", {}, "").
expect(to_int(to_text(r6["status"])) == 200, "list 200").
expect(Strings.contains(to_text(r6["body"]), "["), "list is JSON").
let r7 be App.app_handle(app, "GET", "/nope", {}, "").
expect(to_int(to_text(r7["status"])) == 404, "unknown route 404").

# model helpers
let id2 be App.model_create(users, {"email": "bob@example.com", "password_hash": "x"}).
expect(id2 == 2, "model_create id").
let found be App.model_find(users, 1).
let fm as Map[Any, Any] be found.
expect(to_text(fm["email"]) == "ada@example.com", "model_find").
expect(type_of(App.model_find(users, 999)) == "Nil", "model_find missing").
expect(App.model_count(users) == 2, "model_count").
let rows be App.model_query(users, "WHERE email LIKE ? ORDER BY id", ["%@example.com"]).
expect(len(rows) == 2, "model_query").
expect(App.model_update(users, 1, {"email": "ada@new.com"}) == 1, "model_update").
expect(App.model_delete(users, 2) == 1, "model_delete").
expect(App.model_count(users) == 1, "count after delete").

# model_create ignores unknown keys
let id3 be App.model_create(users, {"email": "c@example.com", "password_hash": "y", "not_a_column": "z"}).
expect(type_of(id3) == "Int" and id3 > 0, "unknown keys ignored").
# invalid table identifier rejected
let badtbl be false.
attempt
  let badm be App.model(app.db, "users; DROP TABLE users", ["email"]).
  App.model_create(badm, {"email": "x"}).
rescue e as Error
  set badtbl to true.
end
expect(badtbl, "invalid table name rejected").

# migrations helper
expect(len(App.migration_status(app.db)) == 1, "migration status").
App.app_close(app).
print("framework_test: all assertions passed").
