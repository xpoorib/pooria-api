# server.por — the POORIA Language API: a REST service dedicated to the
# POORIA language. A POORIA client (client.por) talks to it over HTTP,
# the API persists everything in SQLite and runs compiler jobs
# (`por check`, `por run`, `por docs`) on demand:
#
#   POORIA program  --HTTP-->  this API  --SQL-->  SQLite database
#                        \--fork/exec-->  por check | por run | por docs
#
# Envelope contract: api/envelope.por (docs/API-SERVICE.md).
#
# Configuration (environment variables):
#   POR_API_HOST            bind address            (default 127.0.0.1)
#   POR_API_PORT            port; 0 = ephemeral     (default 8787)
#   POR_API_DB              SQLite file             (default pooria-api.db)
#   POR_API_RUN_TIMEOUT_MS  max ms for one run job  (default 10000)
#   POR_API_DISABLE_EXEC    1 = compiler endpoints answer 501
#   POR_API_POR             por binary for compiler jobs (default ./por;
#                           System.argv0() is the script path, not the
#                           binary, so the server cannot discover it)
#
# Development-grade service: binds to loopback, no authentication.
# Run it from the repository root: `por run api/server.por`.
use App.
use Web.
use Strings.
use JSON.
use System.
use Files.
use Time.
use Collections.
use Math.
use Database.
use "envelope.por".

# Read a non-negative Int from the environment (fallback on garbage).
function env_int(name as Text, fallback as Int) as Int
  let n be 0.
  attempt
    set n to to_int(System.env_or(name, to_text(fallback))).
  rescue e as Error
    return fallback.
  end
  if n < 0 then
    return fallback.
  end
  return n.
end

let host be System.env_or("POR_API_HOST", "127.0.0.1").
let port be env_int("POR_API_PORT", 8787).
let db_path be System.env_or("POR_API_DB", "pooria-api.db").
let run_timeout be env_int("POR_API_RUN_TIMEOUT_MS", 10000).
if run_timeout < 1 then
  set run_timeout to 10000.
end
let disable_exec be System.env_or("POR_API_DISABLE_EXEC", "0") == "1".
let por_bin be System.env_or("POR_API_POR", "./por").

# Probe the compiler once: child processes may be unavailable (Windows
# build) and POR_API_DISABLE_EXEC turns the job endpoints off for tests.
let can_exec be true.
let runtime_version be "unknown".
attempt
  let vr be System.exec_opts([por_bin, "version"], {"timeout_ms": 10000}).
  if vr.ok then
    let parts as List[Any] be Strings.split(Strings.trim(vr.stdout), " ").
    if len(parts) >= 2 then
      set runtime_version to to_text(parts[1]).
    end
  else
    set can_exec to false.
  end
rescue e as Error
  set can_exec to false.
end
if disable_exec then
  set can_exec to false.
end

# Scratch space for compiler jobs (sibling of the database file).
let scratch be db_path + "-scratch".
attempt
  Files.mkdir(scratch).
rescue e as Error
  nil.
end
let no_params as List[Any] be [].

# Run one compiler job against `source`: writes a scratch file, execs
# `por <kind> <file>` with a timeout, returns the captured result.
# Jobs run strictly sequentially (System.exec blocks the server).
function compile_job(kind as Text, source as Text, timeout_ms as Int) as Map[Any, Any]
  let file be scratch + "/job-" + to_text(System.pid()) + "-" + to_text(Time.now()) + ".por".
  Files.write(file, source).
  let started be Time.clock().
  let exit_code be -1.
  let out be "".
  let err be "".
  let timed_out be false.
  attempt
    let r be System.exec_opts([por_bin, kind, file], {"timeout_ms": timeout_ms}).
    set exit_code to r.code.
    set out to r.stdout.
    set err to r.stderr.
  rescue e as Error
    let msg be App.error_message(e).
    if Strings.contains(msg, "timed out") then
      set timed_out to true.
    else
      set err to msg.
    end
  end
  let duration be Math.floor((Time.clock() - started) * 1000.0).
  if Strings.length(out) > 32768 then
    set out to Strings.slice(out, 0, 32768).
  end
  if Strings.length(err) > 32768 then
    set err to Strings.slice(err, 0, 32768).
  end
  if Files.exists(file) then
    Files.remove(file).
  end
  # The scratch path is an implementation detail: hide it from clients.
  set out to Strings.replace(out, file, "<source>").
  set err to Strings.replace(err, file, "<source>").
  return {
    "exit_code": exit_code,
    "stdout": out,
    "stderr": err,
    "timed_out": timed_out,
    "duration_ms": duration
  }.
end

# Non-empty diagnostic lines of a check job (stdout carries the OK line,
# stderr the diagnostics).
function check_diagnostics(res as Map[Any, Any], ok as Bool) as List[Any]
  let lines be [].
  let all as List[Any] be Strings.split(to_text(res["stdout"]) + "\n" + to_text(res["stderr"]), "\n").
  for ln in all do
    let line be Strings.trim(to_text(ln)).
    if Strings.length(line) > 0 then
      if not (ok and Strings.contains(line, ": OK (")) then
        Collections.push(lines, line).
      end
    end
  end
  return lines.
end

# The stdlib module index as `por docs lib --json` (multi-document JSON:
# top-level objects are separated by "}\n{").
function stdlib_modules() as List[Any]
  let r be System.exec_opts([por_bin, "docs", "lib", "--json"], {"timeout_ms": 30000}).
  let joined be Strings.replace(r.stdout, "}\n{", "},{").
  let parsed be JSON.decode_or("[" + joined + "]", nil).
  if type_of(parsed) != "List" then
    App.fail("internal", "stdlib index could not be parsed").
  end
  let out be [].
  let mods as List[Any] be parsed.
  for m in mods do
    let mm as Map[Any, Any] be m.
    let fns be [].
    let items as List[Any] be mm["items"].
    for it in items do
      let im as Map[Any, Any] be it.
      if to_text(im["kind"]) == "function" then
        Collections.push(fns, {"name": to_text(im["name"]), "signature": to_text(im["signature"])}).
      end
    end
    Collections.push(out, {
      "name": to_text(mm["module"]),
      "source": to_text(mm["source"]),
      "functions": fns
    }).
  end
  return out.
end

# ---- application ----------------------------------------------------------

let cfg be App.default_config().
set cfg.host to host.
set cfg.port to port.
set cfg.database to db_path.
let app be App.create("pooria-api", cfg).

App.run_migrations(app.db, [
  App.migration(1, "programs", "CREATE TABLE programs(id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL, source TEXT NOT NULL, created_ms INTEGER NOT NULL, updated_ms INTEGER NOT NULL)"),
  App.migration(2, "runs", "CREATE TABLE runs(id INTEGER PRIMARY KEY AUTOINCREMENT, program_id INTEGER NOT NULL, exit_code INTEGER NOT NULL, timed_out INTEGER NOT NULL, stdout TEXT NOT NULL, stderr TEXT NOT NULL, duration_ms INTEGER NOT NULL, ran_ms INTEGER NOT NULL)")
]).

let programs be App.model(app.db, "programs", ["name", "source", "created_ms", "updated_ms"]).
let runs be App.model(app.db, "runs", ["program_id", "exit_code", "timed_out", "stdout", "stderr", "duration_ms", "ran_ms"]).

App.app_use(app, App.security_mw()).
App.app_use(app, App.logging()).

# Unknown route -> envelope 404.
App.app_on_not_found(app, function(req as WebRequest) as Any
  return envelope.error(404, "not_found", "no route for " + req.method + " " + req.path).
end).

# Route helpers (defined before the routes that call them).

# Path parameter :id as a positive Int, else fault -> 400.
function path_id(ctx as Map[Any, Any]) as Int
  let n be 0.
  attempt
    set n to to_int(App.ctx_param(ctx, "id")).
  rescue e as Error
    App.fail("fault", "id must be an integer").
  end
  if n < 1 then
    App.fail("fault", "id must be a positive integer").
  end
  return n.
end

# The program row or a raised not_found (-> 404 envelope).
function find_program(id as Int) as Map[Any, Any]
  let p be App.model_find(programs, id).
  if type_of(p) == "Nil" then
    App.fail("not_found", "no program with id " + to_text(id)).
  end
  let pm as Map[Any, Any] be p.
  return pm.
end

function require_exec() as Bool
  if not can_exec then
    return false.
  end
  return true.
end

function exec_disabled() as WebResponse
  return envelope.error(501, "unsupported", "compiler endpoints are disabled in this server").
end

App.get(app, "/api/health", function(ctx as Map[Any, Any]) as Any
  return envelope.ok(200, {"status": "up"}).
end).

App.get(app, "/api/version", function(ctx as Map[Any, Any]) as Any
  return envelope.ok(200, {"language": "pooria", "version": runtime_version, "api": "1"}).
end).

App.get(app, "/api/modules", function(ctx as Map[Any, Any]) as Any
  if not require_exec() then
    return exec_disabled().
  end
  return envelope.ok(200, stdlib_modules()).
end).

App.get(app, "/api/programs", function(ctx as Map[Any, Any]) as Any
  let rows be App.model_query(programs, "ORDER BY id", no_params).
  return envelope.ok(200, rows).
end).

App.post(app, "/api/programs", function(ctx as Map[Any, Any]) as Any
  let data be App.ctx_json(ctx).
  App.validate_or_fail(data, {
    "name": ["required", "text", "maxlen:80"],
    "source": ["required", "text", "maxlen:200000"]
  }).
  let now be Time.now().
  let id be App.model_create(programs, {
    "name": to_text(data["name"]),
    "source": to_text(data["source"]),
    "created_ms": now,
    "updated_ms": now
  }).
  return envelope.ok(201, App.model_find(programs, id)).
end).

App.get(app, "/api/programs/:id", function(ctx as Map[Any, Any]) as Any
  let id be path_id(ctx).
  return envelope.ok(200, find_program(id)).
end).

App.put(app, "/api/programs/:id", function(ctx as Map[Any, Any]) as Any
  let id be path_id(ctx).
  let cur be find_program(id).
  let data be App.ctx_json(ctx).
  if len(data) == 0 then
    App.fail("fault", "request body must update at least one of: name, source").
  end
  # Absent keys keep the stored value; present keys (even null) are
  # validated, so an explicit null fails as "required".
  let name_v be cur["name"].
  if Web.has_key(data, "name") then
    set name_v to data["name"].
  end
  let src_v be cur["source"].
  if Web.has_key(data, "source") then
    set src_v to data["source"].
  end
  App.validate_or_fail({"name": name_v, "source": src_v}, {
    "name": ["required", "text", "maxlen:80"],
    "source": ["required", "text", "maxlen:200000"]
  }).
  App.model_update(programs, id, {
    "name": to_text(name_v),
    "source": to_text(src_v),
    "updated_ms": Time.now()
  }).
  return envelope.ok(200, App.model_find(programs, id)).
end).

App.del(app, "/api/programs/:id", function(ctx as Map[Any, Any]) as Any
  let id be path_id(ctx).
  let changed be App.model_delete(programs, id).
  if changed == 0 then
    App.fail("not_found", "no program with id " + to_text(id)).
  end
  Database.exec(app.db, "DELETE FROM runs WHERE program_id = ?", [id]).
  return envelope.no_content().
end).

App.post(app, "/api/programs/:id/run", function(ctx as Map[Any, Any]) as Any
  let id be path_id(ctx).
  let p be find_program(id).
  if not require_exec() then
    return exec_disabled().
  end
  let body be App.ctx_json(ctx).
  let eff_timeout be run_timeout.
  if Web.has_key(body, "timeout_ms") then
    if type_of(body["timeout_ms"]) == "Int" then
      let ti as Int be body["timeout_ms"].
      if ti >= 100 and ti <= run_timeout then
        set eff_timeout to ti.
      end
    end
  end
  let res be compile_job("run", to_text(p["source"]), eff_timeout).
  let flag be 0.
  if res["timed_out"] == true then
    set flag to 1.
  end
  let run_id be App.model_create(runs, {
    "program_id": id,
    "exit_code": to_int(to_text(res["exit_code"])),
    "timed_out": flag,
    "stdout": to_text(res["stdout"]),
    "stderr": to_text(res["stderr"]),
    "duration_ms": to_int(to_text(res["duration_ms"])),
    "ran_ms": Time.now()
  }).
  return envelope.ok(200, {
    "run_id": run_id,
    "exit_code": res["exit_code"],
    "timed_out": res["timed_out"],
    "stdout": res["stdout"],
    "stderr": res["stderr"],
    "duration_ms": res["duration_ms"]
  }).
end).

App.get(app, "/api/programs/:id/runs", function(ctx as Map[Any, Any]) as Any
  let id be path_id(ctx).
  let prog be find_program(id).
  let rows be App.model_query(runs, "WHERE program_id = ? ORDER BY id", [id]).
  let out be [].
  for r in rows do
    let rm as Map[Any, Any] be r.
    let was_timeout be false.
    if to_int(to_text(rm["timed_out"])) == 1 then
      set was_timeout to true.
    end
    Collections.push(out, {
      "id": rm["id"],
      "program_id": rm["program_id"],
      "exit_code": rm["exit_code"],
      "timed_out": was_timeout,
      "stdout": rm["stdout"],
      "stderr": rm["stderr"],
      "duration_ms": rm["duration_ms"],
      "ran_ms": rm["ran_ms"]
    }).
  end
  return envelope.ok(200, out).
end).

App.post(app, "/api/check", function(ctx as Map[Any, Any]) as Any
  let data be App.ctx_json(ctx).
  App.validate_or_fail(data, {"source": ["required", "text", "maxlen:200000"]}).
  if not require_exec() then
    return exec_disabled().
  end
  let res be compile_job("check", to_text(data["source"]), run_timeout).
  let ok be to_int(to_text(res["exit_code"])) == 0.
  return envelope.ok(200, {"ok": ok, "diagnostics": check_diagnostics(res, ok)}).
end).

# ---- serve ----------------------------------------------------------------

# App.start_app resets the Web error handler to the framework default;
# install the envelope handler after it and drive the poll loop directly.
App.start_app(app).
Web.on_error(app.web, envelope.errors()).
print("pooria-api listening on http://" + host + ":" + to_text(App.app_port(app))).
while true do
  Web.serve_once(app.web, 100).
end
