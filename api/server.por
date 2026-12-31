# server.por — the POORIA Language API: a REST service dedicated to the
# POORIA language. A POORIA client (client.por) talks to it over HTTP,
# the API persists everything in SQLite and runs compiler jobs
# (`por check`, `por run`, `por docs`, `por fmt`) on demand:
#
#   POORIA program  --HTTP-->  this API  --SQL-->  SQLite database
#                        \--fork/exec-->  por check | por run | por docs | por fmt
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
use "lsp.por".
use "sem.por".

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
# `api` remains the legacy major identifier for v1 clients. The full
# additive contract is versioned separately and advertised by both info
# endpoints.
let api_contract_version be "2.0".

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

# JSON request bodies are objects. App.ctx_json is intentionally a typed
# framework helper; this boundary check gives malformed JSON values a
# consistent 400 response instead of a type-error/500.
function request_json(ctx as Map[Any, Any]) as Map[Any, Any]
  # App.build_context converts JSON null and an absent body to {}.  Inspect
  # non-empty raw JSON before using that normalized value, otherwise an
  # optional-body route such as /api/lsp/sync silently accepts null.  Keep
  # the legacy zero-length-body-as-{} behavior for v1 compatibility.
  let raw as Text be to_text(ctx["body"]).
  let ctype as Text be Strings.lower(Web.header_value(ctx["headers"], "content-type")).
  if Strings.contains(ctype, "json") and Strings.length(raw) > 0 then
    if not JSON.is_valid(raw) then
      App.fail("fault", "request body is not valid JSON").
    end
    let raw_value as Any be JSON.decode(raw).
    if type_of(raw_value) != "Map" then
      App.fail("fault", "request body must be a JSON object").
    end
  end
  let value as Any be ctx["json"].
  if type_of(value) != "Map" then
    App.fail("fault", "request body must be a JSON object").
  end
  let data as Map[Any, Any] be value.
  return data.
end

function validate_semantic_data(data as Map[Any, Any]) as Void
  let msg be sem.validate_v2(data).
  if Strings.length(msg) > 0 then
    App.fail("validation", JSON.encode({"request": msg})).
  end
end

function validate_semantic_sync(data as Map[Any, Any]) as Void
  let msg be sem.validate_sync(data).
  if Strings.length(msg) > 0 then
    App.fail("validation", JSON.encode({"request": msg})).
  end
end

# App's generic int rule also accepts integer-like text and Num values for
# form clients. Normalize those values once so every endpoint, including
# the native semantic bridge, sees the same Int coordinates. Fractional
# values and negative coordinates are validation errors, not silent 0s.
function normalize_position(data as Map[Any, Any]) as Void
  let has_line be Web.has_key(data, "line").
  let has_col be Web.has_key(data, "col").
  if not has_line and not has_col then
    return.
  end
  if not has_line then
    App.fail("validation", JSON.encode({"line": "is required"})).
  end
  if not has_col then
    App.fail("validation", JSON.encode({"col": "is required"})).
  end
  attempt
    set data["line"] to to_int(to_text(data["line"])).
  rescue e as Error
    App.fail("validation", JSON.encode({"line": "must be an integer"})).
  end
  let ln as Int be data["line"].
  if ln < 0 then
    App.fail("validation", JSON.encode({"line": "must be at least 0"})).
  end
  attempt
    set data["col"] to to_int(to_text(data["col"])).
  rescue e as Error
    App.fail("validation", JSON.encode({"col": "must be an integer"})).
  end
  let cv as Int be data["col"].
  if cv < 0 then
    App.fail("validation", JSON.encode({"col": "must be at least 0"})).
  end
end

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

# Run `por fmt` on `source`: the formatter rewrites the scratch file in
# place; read it back. Returns {ok, source, diagnostics, timed_out}.
function format_job(source as Text, timeout_ms as Int) as Map[Any, Any]
  let file be scratch + "/fmt-" + to_text(System.pid()) + "-" + to_text(Time.now()) + ".por".
  Files.write(file, source).
  let exit_code be -1.
  let err be "".
  let timed_out be false.
  attempt
    let r be System.exec_opts([por_bin, "fmt", file], {"timeout_ms": timeout_ms}).
    set exit_code to r.code.
    set err to r.stderr.
  rescue e as Error
    let msg be App.error_message(e).
    if Strings.contains(msg, "timed out") then
      set timed_out to true.
    else
      set err to msg.
    end
  end
  set err to Strings.replace(err, file, "<source>").
  let formatted be source.
  let diags be [].
  let fmt_ok be exit_code == 0 and Files.exists(file).
  if timed_out then
    Collections.push(diags, {"line": 0, "col": 0, "severity": "error",
                             "message": "format timed out", "raw": "",
                             "parsed": false}).
  end
  if not timed_out and fmt_ok then
    set formatted to Files.read(file).
  end
  if not timed_out and not fmt_ok then
    set diags to lsp.parse_check_output("", err, false).
    if len(diags) == 0 then
      Collections.push(diags, {"line": 0, "col": 0, "severity": "error",
                               "message": "format failed (exit " + to_text(exit_code) + ")",
                               "raw": "", "parsed": false}).
    end
  end
  if Files.exists(file) then
    Files.remove(file).
  end
  return {"ok": exit_code == 0 and not timed_out, "source": formatted,
          "diagnostics": diags, "timed_out": timed_out}.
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
    let typs be [].
    let items as List[Any] be mm["items"].
    for it in items do
      let im as Map[Any, Any] be it.
      # `por docs --json` lines are 1-based; every API coordinate is 0-based.
      let dline be -1.
      if Collections.has(im, "line") then
        set dline to to_int(to_text(im["line"])) - 1.
      end
      let entry be {"name": to_text(im["name"]),
                    "signature": to_text(im["signature"]),
                    "doc": to_text(im["doc"]),
                    "line": dline}.
      if to_text(im["kind"]) == "function" then
        Collections.push(fns, entry).
      end
      if to_text(im["kind"]) == "type" then
        Collections.push(typs, entry).
      end
    end
    Collections.push(out, {
      "name": to_text(mm["module"]),
      "source": to_text(mm["source"]),
      "functions": fns,
      "types": typs
    }).
  end
  return out.
end

# Stdlib index cached at boot (AFTER stdlib_modules is defined — top
# level runs sequentially): /api/completion, /api/hover, /api/signature,
# /api/definition and /api/symbols/search serve it without a compiler
# round-trip per keystroke. Empty when exec is off or the probe failed
# (those endpoints then degrade to document-local analysis; /api/modules
# still re-runs `por docs` on demand as before).
let stdlib_cache as List[Any] be [].
if can_exec then
  attempt
    set stdlib_cache to stdlib_modules().
  rescue e as Error
    set stdlib_cache to [].
  end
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

# A caller-supplied timeout is not a hint: reject wrong types and values
# outside the documented 100..server-cap range instead of silently running
# with a different timeout.
function requested_timeout(body as Map[Any, Any]) as Int
  if not Web.has_key(body, "timeout_ms") then
    return run_timeout.
  end
  if type_of(body["timeout_ms"]) != "Int" then
    App.fail("validation", JSON.encode({"timeout_ms": "must be an integer"})).
  end
  let value as Int be body["timeout_ms"].
  if value < 100 or value > run_timeout then
    App.fail("validation", JSON.encode({
      "timeout_ms": "must be between 100 and " + to_text(run_timeout)
    })).
  end
  return value.
end

App.get(app, "/api/health", function(ctx as Map[Any, Any]) as Any
  return envelope.ok(200, {"status": "up"}).
end).

App.get(app, "/api/version", function(ctx as Map[Any, Any]) as Any
  return envelope.ok(200, {"language": "pooria", "version": runtime_version,
                           "api": "1", "contract_version": api_contract_version}).
end).

App.get(app, "/api/modules", function(ctx as Map[Any, Any]) as Any
  if not require_exec() then
    return exec_disabled().
  end
  if len(stdlib_cache) > 0 then
    return envelope.ok(200, stdlib_cache).
  end
  return envelope.ok(200, stdlib_modules()).
end).

App.get(app, "/api/programs", function(ctx as Map[Any, Any]) as Any
  let rows be App.model_query(programs, "ORDER BY id", no_params).
  return envelope.ok(200, rows).
end).

App.post(app, "/api/programs", function(ctx as Map[Any, Any]) as Any
  let data be request_json(ctx).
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
  let data be request_json(ctx).
  if not Web.has_key(data, "name") and not Web.has_key(data, "source") then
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
  let body be request_json(ctx).
  let eff_timeout be requested_timeout(body).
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
  let data be request_json(ctx).
  App.validate_or_fail(data, {"source": ["required", "text", "maxlen:200000"]}).
  if not require_exec() then
    return exec_disabled().
  end
  let res be compile_job("check", to_text(data["source"]), run_timeout).
  let ok be to_int(to_text(res["exit_code"])) == 0.
  let diags be lsp.parse_check_output(to_text(res["stdout"]), to_text(res["stderr"]), ok).
  return envelope.ok(200, {"ok": ok, "diagnostics": diags}).
end).

# ---- language intelligence (LSP surface for pooria-lsp) -------------------
# Coordinates are 0-based everywhere (see GET /api/capabilities). The six
# analysis endpoints below are answered by the POORIA compiler's real
# AST + semantic analysis through api/sem.por (version-keyed, multi-file,
# stable symbol ids) — see docs/API-SERVICE.md. `signature`, `code_actions`
# and `search` remain document-structural (documented limitations).

function pos_rules() as Map[Any, Any]
  return {"source": ["required", "text", "maxlen:200000"],
          "line": ["required", "int"],
          "col": ["required", "int"]}.
end

App.get(app, "/api/capabilities", function(ctx as Map[Any, Any]) as Any
  return envelope.ok(200, {
    "api": "1",
    "contract_version": api_contract_version,
    "language": {"name": "pooria", "version": runtime_version},
    "coordinates": {"position_encoding": "utf-8-bytes",
                    "line_base": 0, "col_base": 0},
    "features": {
      "diagnostics": {"endpoint": "/api/check", "method": "POST"},
      "completion": {"endpoint": "/api/completion", "method": "POST"},
      "hover": {"endpoint": "/api/hover", "method": "POST"},
      "signatureHelp": {"endpoint": "/api/signature", "method": "POST"},
      "documentSymbol": {"endpoint": "/api/symbols", "method": "POST"},
      "definition": {"endpoint": "/api/definition", "method": "POST"},
      "references": {"endpoint": "/api/references", "method": "POST"},
      "rename": {"endpoint": "/api/rename", "method": "POST"},
      "formatting": {"endpoint": "/api/format", "method": "POST"},
      "codeAction": {"endpoint": "/api/code_actions", "method": "POST"},
      "workspaceSymbol": {"endpoint": "/api/symbols/search", "method": "GET"},
      "client_side": ["semanticTokens", "documentHighlight", "foldingRange",
                      "inlayHints"]
    },
    "semantic": {
      "engine": "pooria-ast-sema",
      "endpoints": ["completion", "hover", "definition", "references",
                    "rename", "symbols"],
      "sync": {"endpoint": "/api/lsp/sync", "method": "POST"},
      "features": {"stable_ids": true, "incremental": true,
                   "multi_file": true, "versioned_documents": true,
                   "lsp_ranges": true, "types_and_signatures": true},
      "resolution": "compiler AST + scope analysis (real bindings)",
      "notes": [
        "ranges are 0-based LSP ranges over UTF-8 byte columns",
        "symbol ids: <uri>#<container>#<kind>#<name>#<ordinal>",
        "analysis is version-keyed: sessions and results are reused while document URIs, content, and versions hold",
        "signatureHelp, code_actions and symbol search remain document-structural",
        "import completion lists module names (module discovery is not semantic)"
      ]
    },
    "keywords": lsp.keywords(),
    "prelude": lsp.prelude_entries(),
    "builtin_types": lsp.builtin_types(),
    "limits": {"source_max_chars": 200000, "completion_items_max": 200,
               "search_results_max": 100, "documents_max": 128,
               "references_scope": "all synced documents",
               "resolution": "semantic (compiler AST + scope analysis)",
               "structural_endpoints": ["signatureHelp", "codeAction",
                                        "workspaceSymbol", "use completion"],
               "limitations": [
                 "record-literal field names are not position-indexed",
                 "dynamic Any/Error receivers have limited member resolution",
                 "bare use Name. module rename is refused",
                 "rename is refused while same-name occurrences are unresolved",
                 "signatureHelp, codeAction and workspaceSymbol are structural",
                 "use-line module completion is structural"
               ]}
  }).
end).

# POST /api/lsp/sync — manage the synced document set for multi-file
# analysis. Body: {root?, documents?: [{uri, text, version?}], remove?:
# [uri]}. Returns the active versions.
App.post(app, "/api/lsp/sync", function(ctx as Map[Any, Any]) as Any
  let data be request_json(ctx).
  validate_semantic_sync(data).
  let req as Map[Any, Any] be {"op": "sync"}.
  if Collections.has(data, "root") then
    set req["root"] to to_text(data["root"]).
  end
  if Collections.has(data, "documents") then
    set req["documents"] to data["documents"].
  end
  if Collections.has(data, "remove") then
    set req["remove"] to data["remove"].
  end
  let r be sem.call(req).
  if not sem.ok_field(r) then
    App.fail("fault", sem.err_text(r)).
  end
  let p as Map[Any, Any] be r["payload"].
  return envelope.ok(200, {"docs": p["docs"], "versions": r["versions"],
                           "engine": "pooria-ast-sema"}).
end).

App.post(app, "/api/completion", function(ctx as Map[Any, Any]) as Any
  let data be request_json(ctx).
  App.validate_or_fail(data, pos_rules()).
  normalize_position(data).
  validate_semantic_data(data).
  let source be to_text(data["source"]).
  let ln be to_int(to_text(data["line"])).
  let col be to_int(to_text(data["col"])).
  # Import completion is the one structural case: `use ` asks which
  # modules exist (filesystem/registry knowledge), not what a name means.
  let txt be lsp.line_at(lsp.lines(source), ln).
  let pfx be sem.prefix_at(source, ln, col).
  # after_use matches on the text before the WORD START (v1 ws semantics)
  if lsp.after_use(txt, col - Strings.length(pfx)) then
    let v1 be lsp.completion(stdlib_cache, source, ln, col).
    set v1["engine"] to "structural".
    set v1["note"] to "import completion lists module names (module discovery is not semantic)".
    return envelope.ok(200, v1).
  end
  let req be sem.pos_req(data, "completion").
  set req["prefix"] to pfx.
  let r be sem.call(req).
  if not sem.ok_field(r) then
    App.fail("fault", sem.err_text(r)).
  end
  let out be sem.completion_of(r, ln, col, to_text(req["prefix"]), "default").
  return envelope.ok(200, sem.merge_static_items(out, to_text(req["prefix"]),
                                                 lsp.keywords(),
                                                 lsp.prelude_entries())).
end).

App.post(app, "/api/hover", function(ctx as Map[Any, Any]) as Any
  let data be request_json(ctx).
  App.validate_or_fail(data, pos_rules()).
  normalize_position(data).
  validate_semantic_data(data).
  let req be sem.pos_req(data, "hover").
  let r be sem.call(req).
  if not sem.ok_field(r) then
    App.fail("fault", sem.err_text(r)).
  end
  return envelope.ok(200, sem.hover_of(r, stdlib_cache, to_text(req["uri"]),
                                       lsp.prelude_entries(),
                                       lsp.builtin_types())).
end).

App.post(app, "/api/signature", function(ctx as Map[Any, Any]) as Any
  let data be request_json(ctx).
  App.validate_or_fail(data, pos_rules()).
  normalize_position(data).
  validate_semantic_data(data).
  return envelope.ok(200, lsp.signature_help(stdlib_cache, to_text(data["source"]),
                                             data["line"], data["col"])).
end).

App.post(app, "/api/symbols", function(ctx as Map[Any, Any]) as Any
  let data be request_json(ctx).
  App.validate_or_fail(data, {"source": ["required", "text", "maxlen:200000"]}).
  validate_semantic_data(data).
  normalize_position(data).
  let r be sem.call(sem.pos_req(data, "symbols")).
  if not sem.ok_field(r) then
    App.fail("fault", sem.err_text(r)).
  end
  return envelope.ok(200, sem.symbols_of(r)).
end).

App.post(app, "/api/definition", function(ctx as Map[Any, Any]) as Any
  let data be request_json(ctx).
  App.validate_or_fail(data, pos_rules()).
  normalize_position(data).
  validate_semantic_data(data).
  let req be sem.pos_req(data, "definition").
  let r be sem.call(req).
  if not sem.ok_field(r) then
    App.fail("fault", sem.err_text(r)).
  end
  return envelope.ok(200, sem.definition_of(r, stdlib_cache,
                                            to_text(req["uri"]))).
end).

App.post(app, "/api/references", function(ctx as Map[Any, Any]) as Any
  let data be request_json(ctx).
  App.validate_or_fail(data, pos_rules()).
  normalize_position(data).
  validate_semantic_data(data).
  let r be sem.call(sem.pos_req(data, "references")).
  if not sem.ok_field(r) then
    App.fail("fault", sem.err_text(r)).
  end
  return envelope.ok(200, sem.references_of(r)).
end).

App.post(app, "/api/rename", function(ctx as Map[Any, Any]) as Any
  let data be request_json(ctx).
  App.validate_or_fail(data, {"source": ["required", "text", "maxlen:200000"],
                              "line": ["required", "int"],
                              "col": ["required", "int"],
                              "new_name": ["required", "text", "maxlen:64"]}).
  normalize_position(data).
  validate_semantic_data(data).
  let r be sem.call(sem.pos_req(data, "rename")).
  if not sem.ok_field(r) then
    App.fail("fault", sem.err_text(r)).
  end
  let out be sem.rename_of(r).
  if out["ok"] == false then
    App.fail("fault", to_text(out["reason"])).
  end
  return envelope.ok(200, out).
end).

App.post(app, "/api/format", function(ctx as Map[Any, Any]) as Any
  let data be request_json(ctx).
  App.validate_or_fail(data, {"source": ["required", "text", "maxlen:200000"]}).
  if not require_exec() then
    return exec_disabled().
  end
  let r be format_job(to_text(data["source"]), run_timeout).
  return envelope.ok(200, {"ok": r["ok"], "source": r["source"],
                           "diagnostics": r["diagnostics"]}).
end).

App.post(app, "/api/code_actions", function(ctx as Map[Any, Any]) as Any
  let data be request_json(ctx).
  App.validate_or_fail(data, {"source": ["required", "text", "maxlen:200000"]}).
  validate_semantic_data(data).
  let diags be [].
  if Web.has_key(data, "diagnostics") then
    if type_of(data["diagnostics"]) != "List" then
      App.fail("fault", "diagnostics must be a list").
    end
    set diags to data["diagnostics"].
  end
  return envelope.ok(200, {"actions": lsp.code_actions(stdlib_cache,
                                                       to_text(data["source"]), diags)}).
end).

App.get(app, "/api/symbols/search", function(ctx as Map[Any, Any]) as Any
  let q be Strings.trim(App.ctx_query_get(ctx, "q", "")).
  if q == "" then
    App.fail("fault", "query parameter 'q' is required").
  end
  let rows be App.model_query(programs, "ORDER BY id", no_params).
  return envelope.ok(200, {"query": q,
                           "results": lsp.search_symbols(stdlib_cache, rows, q)}).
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
