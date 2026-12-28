# client.por — POORIA client for the POORIA Language API.
#
# This is the "language -> API" half of the connection chain: ordinary
# POORIA code calling the service over HTTP with the language's own
# Web client. Every function returns a decoded result Map:
#
#   {"ok": Bool, "status": Int, "data": Any, "error": Any}
#
# `ok` mirrors the envelope's "ok"; `error` is {code, message} or nil.
# See docs/API-SERVICE.md for the endpoint catalogue.
use Web.
use JSON.
use Strings.

# Decode an HttpResult into the standard client result shape.
function decode(r as HttpResult) as Map[Any, Any]
  if Strings.length(r.body) == 0 then
    if r.status >= 200 and r.status < 300 then
      return {"ok": true, "status": r.status, "data": nil, "error": nil}.
    end
    return {
      "ok": false,
      "status": r.status,
      "data": nil,
      "error": {"code": "empty", "message": "HTTP " + to_text(r.status)}
    }.
  end
  let d be JSON.decode_or(r.body, nil).
  if type_of(d) != "Map" then
    return {
      "ok": false,
      "status": r.status,
      "data": nil,
      "error": {"code": "bad_response", "message": Strings.slice(r.body, 0, 200)}
    }.
  end
  let dm as Map[Any, Any] be d.
  if not Web.has_key(dm, "ok") then
    return {
      "ok": false,
      "status": r.status,
      "data": nil,
      "error": {"code": "bad_response", "message": "envelope without 'ok' field"}
    }.
  end
  let ok be dm["ok"] == true.
  let data as Any be nil.
  if Web.has_key(dm, "data") then
    set data to dm["data"].
  end
  let err as Any be nil.
  if Web.has_key(dm, "error") then
    set err to dm["error"].
  end
  return {"ok": ok, "status": r.status, "data": data, "error": err}.
end

# ---- service info ---------------------------------------------------------

function health(base as Text) as Map[Any, Any]
  return decode(Web.get(base + "/api/health")).
end

function version(base as Text) as Map[Any, Any]
  return decode(Web.get(base + "/api/version")).
end

function modules(base as Text) as Map[Any, Any]
  return decode(Web.get(base + "/api/modules")).
end

# ---- programs CRUD --------------------------------------------------------

function list_programs(base as Text) as Map[Any, Any]
  return decode(Web.get(base + "/api/programs")).
end

function save_program(base as Text, name as Text, source as Text) as Map[Any, Any]
  return decode(Web.post_json(base + "/api/programs", {"name": name, "source": source})).
end

function get_program(base as Text, id as Int) as Map[Any, Any]
  return decode(Web.get(base + "/api/programs/" + to_text(id))).
end

function update_program(base as Text, id as Int, fields as Map[Any, Any]) as Map[Any, Any]
  return decode(Web.put_json(base + "/api/programs/" + to_text(id), fields)).
end

function delete_program(base as Text, id as Int) as Map[Any, Any]
  return decode(Web.del(base + "/api/programs/" + to_text(id))).
end

# ---- language jobs --------------------------------------------------------

# Compile-check a source string; data = {ok, diagnostics}.
function check_source(base as Text, source as Text) as Map[Any, Any]
  return decode(Web.post_json(base + "/api/check", {"source": source})).
end

# Run a stored program; data = {run_id, exit_code, timed_out, stdout,
# stderr, duration_ms}. Optional timeout_ms (100..server cap).
function run_program(base as Text, id as Int) as Map[Any, Any]
  return decode(Web.post_json(base + "/api/programs/" + to_text(id) + "/run", {})).
end

function run_program_opts(base as Text, id as Int, timeout_ms as Int) as Map[Any, Any]
  return decode(Web.post_json(
    base + "/api/programs/" + to_text(id) + "/run",
    {"timeout_ms": timeout_ms})).
end

# Run history of a program (newest last); data = list of run records.
function run_history(base as Text, id as Int) as Map[Any, Any]
  return decode(Web.get(base + "/api/programs/" + to_text(id) + "/runs")).
end
