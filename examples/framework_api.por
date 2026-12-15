# A small JSON API on the App framework, exercised without binding a port
# (App.app_handle dispatches a request through the full middleware stack).
# Run with:  por run examples/framework_api.por
use App.
use Web.
use Strings.

let cfg be App.default_config().
set cfg.database to ":memory:".
set cfg.secret to "example-secret-change-me".
let app be App.create("notes-api", cfg).

App.run_migrations(app.db, [
  App.migration(1, "notes", "CREATE TABLE notes(id INTEGER PRIMARY KEY, body TEXT NOT NULL)")
]).
let notes be App.model(app.db, "notes", ["body"]).

App.app_use(app, App.json_errors()).
App.app_use(app, App.security_mw()).

App.post(app, "/notes", function(ctx as Map[Any, Any]) as Any
  let d be App.ctx_json(ctx).
  App.validate_or_fail(d, {"body": ["required", "maxlen:200"]}).
  let id be App.model_create(notes, {"body": to_text(d["body"])}).
  return Web.json(201, {"id": id}).
end).

App.get(app, "/notes/:id", function(ctx as Map[Any, Any]) as Any
  let id be to_int(App.ctx_param(ctx, "id")).
  let n be App.model_find(notes, id).
  if type_of(n) == "Nil" then
    App.fail("not_found", "no such note").
  end
  return n.
end).

let created be App.app_handle(app, "POST", "/notes",
  {"Content-Type": "application/json"}, "{\"body\":\"buy milk\"}").
print("create -> " + to_text(created["status"]) + " " + to_text(created["body"])).

let bad be App.app_handle(app, "POST", "/notes",
  {"Content-Type": "application/json"}, "{\"body\":\"\"}").
print("invalid -> " + to_text(bad["status"])).

let got be App.app_handle(app, "GET", "/notes/1", {}, "").
print("fetch -> " + to_text(got["status"]) + " " + to_text(got["body"])).

let missing be App.app_handle(app, "GET", "/notes/99", {}, "").
print("missing -> " + to_text(missing["status"])).

App.app_close(app).
