# App module: application framework built on Web (HTTP), Database (SQL) and
# Crypto (hashes, tokens). Everything here is ordinary POORIA code: the
# compiler has no knowledge of it, and an application can replace any piece
# by calling Web/Database directly.
#
# Layers
#   Configuration  Config, load_config, env_or, config_get
#   Application    App, create, mount, middleware, routes, on_error, run
#   Controllers    typed handler registration (get/post/put/patch/delete),
#                  route groups with prefixes, resource routes
#   Middleware     json_errors, request_id, logging, cors, security, csrf,
#                  rate_limit, session_middleware, auth_middleware
#   Validation     Rules, check, validate, ValidationError responses
#   Auth           password hashing (Crypto PBKDF2), signup/login records,
#                  bearer tokens and signed session cookies (HMAC-SHA256)
#   Sessions     Sessions, session_new, session_get, session_set,
#                  session_destroy, cookie signing
#   ORM/Models     Model, schema DDL, CRUD helpers over Database
#   Migrations     Migration list helpers over Database.migrate
#   Errors         AppError helpers with status codes, error_response
#
# Error conventions: every framework error is an Error whose kind is one of
# "validation" (422), "unauthorized" (401), "forbidden" (403),
# "not_found" (404), "conflict" (409), "rate_limited" (429),
# "internal" (500) or "fault" (400). `status_of(kind)` maps kinds to codes.

use Web.
use Database.
use Crypto.
use JSON.
use Strings.
use Collections.
use Time.
use System.

native error_make(kind as Text, message as Text) as Any.
native error_kind(e as Error) as Text.
native error_message(e as Error) as Text.

# ---- errors ----------------------------------------------------------------

# Map an error kind to an HTTP status code.
function status_of(kind as Text) as Int
  if kind == "validation" then
    return 422.
  end
  if kind == "unauthorized" then
    return 401.
  end
  if kind == "forbidden" then
    return 403.
  end
  if kind == "not_found" then
    return 404.
  end
  if kind == "conflict" then
    return 409.
  end
  if kind == "rate_limited" then
    return 429.
  end
  if kind == "fault" then
    return 400.
  end
  return 500.
end

# Raise an Error with a framework kind and message.
function fail(kind as Text, message as Text) as Void
  let e be error_make(kind, message).
  raise e.
end

# Convert any Error into a JSON error response. Unknown kinds become 500
# without leaking the message (details go to the error handler's `expose`
# flag).
function error_response(e as Error, expose as Bool) as WebResponse
  let kind be error_kind(e).
  let status be status_of(kind).
  if status >= 500 and not expose then
    return Web.json(status, {"error": "internal", "kind": kind}).
  end
  if kind == "validation" then
    let parsed be JSON.decode_or(error_message(e), nil).
    if type_of(parsed) == "Map" then
      let pm as Map[Any, Any] be parsed.
      return Web.json(422, {"error": "validation", "fields": pm}).
    end
  end
  return Web.json(status, {"error": kind, "message": error_message(e)}).
end

# ---- validation ------------------------------------------------------------

# A Rules value is a Map[Text, List[Text]]: field name -> list of rules.
# Supported rules: "required", "text", "int", "num", "bool", "min:N",
# "max:N", "len:N" (exact text length), "minlen:N", "maxlen:N",
# "oneof:a|b|c", "email" (a@b.c shape). Values arrive as Any (from JSON or
# form decoding) and are checked without raising.
function is_missing(v as Any) as Bool
  if type_of(v) == "Nil" then
    return true.
  end
  if type_of(v) == "Text" then
    return Strings.length(to_text(v)) == 0.
  end
  return false.
end

function rule_param(rule as Text) as Text
  let c be Strings.find(rule, ":").
  if c < 0 then
    return "".
  end
  return Strings.slice(rule, c + 1, Strings.length(rule)).
end

function rule_name(rule as Text) as Text
  let c be Strings.find(rule, ":").
  if c < 0 then
    return rule.
  end
  return Strings.slice(rule, 0, c).
end

function is_email_shape(s as Text) as Bool
  let at be Strings.find(s, "@").
  if at <= 0 then
    return false.
  end
  let dot be Strings.find(s, ".").
  if dot <= at + 1 then
    return false.
  end
  if at >= Strings.length(s) - 1 then
    return false.
  end
  if Strings.contains(s, " ") then
    return false.
  end
  return true.
end

function check_rule(field as Text, value as Any, rule as Text) as Text
  let name be rule_name(rule).
  let param be rule_param(rule).
  if name == "required" then
    if is_missing(value) then
      return field + " is required".
    end
    return "".
  end
  if name == "text" then
    if not is_missing(value) and type_of(value) != "Text" then
      return field + " must be text".
    end
    return "".
  end
  if name == "int" then
    if not is_missing(value) then
      let t be type_of(value).
      if t != "Int" and t != "Num" and t != "Text" then
        return field + " must be an integer".
      end
      if t == "Text" then
        let ok be true.
        let s be to_text(value).
        let i be 0.
        if Strings.length(s) > 0 and Strings.slice(s, 0, 1) == "-" then
          set i to 1.
        end
        if i >= Strings.length(s) then
          set ok to false.
        end
        while i < Strings.length(s) and ok do
          let ch be Strings.slice(s, i, i + 1).
          if Strings.find("0123456789", ch) < 0 then
            set ok to false.
          end
          set i to i + 1.
        end
        if not ok then
          return field + " must be an integer".
        end
      end
    end
    return "".
  end
  if name == "num" then
    if not is_missing(value) then
      let t be type_of(value).
      if t != "Int" and t != "Num" then
        return field + " must be a number".
      end
    end
    return "".
  end
  if name == "bool" then
    if not is_missing(value) and type_of(value) != "Bool" then
      return field + " must be true or false".
    end
    return "".
  end
  if name == "min" then
    let limit be 0.
    attempt
      set limit to to_int(param).
    rescue e as Error
      return "rule min needs a number".
    end
    if type_of(value) == "Int" or type_of(value) == "Num" then
      if to_text(value) != "" then
        let n be to_int(to_text(value)).
        if n < limit then
          return field + " must be at least " + param.
        end
      end
    else if type_of(value) == "Text" then
      if Strings.length(to_text(value)) < limit then
        return field + " must have at least " + param + " characters".
      end
    end
    return "".
  end
  if name == "max" then
    let limit be 0.
    attempt
      set limit to to_int(param).
    rescue e as Error
      return "rule max needs a number".
    end
    if type_of(value) == "Int" or type_of(value) == "Num" then
      if to_text(value) != "" then
        let n be to_int(to_text(value)).
        if n > limit then
          return field + " must be at most " + param.
        end
      end
    else if type_of(value) == "Text" then
      if Strings.length(to_text(value)) > limit then
        return field + " must have at most " + param + " characters".
      end
    end
    return "".
  end
  if name == "len" then
    let limit be 0.
    attempt
      set limit to to_int(param).
    rescue e as Error
      return "rule len needs a number".
    end
    if type_of(value) == "Text" and Strings.length(to_text(value)) != limit then
      return field + " must be exactly " + param + " characters".
    end
    return "".
  end
  if name == "minlen" then
    let limit be 0.
    attempt
      set limit to to_int(param).
    rescue e as Error
      return "rule minlen needs a number".
    end
    if type_of(value) == "Text" and Strings.length(to_text(value)) < limit then
      return field + " must be at least " + param + " characters".
    end
    return "".
  end
  if name == "maxlen" then
    let limit be 0.
    attempt
      set limit to to_int(param).
    rescue e as Error
      return "rule maxlen needs a number".
    end
    if type_of(value) == "Text" and Strings.length(to_text(value)) > limit then
      return field + " must be at most " + param + " characters".
    end
    return "".
  end
  if name == "oneof" then
    if not is_missing(value) then
      let allowed be Strings.split(param, "|").
      let found be false.
      for a in allowed do
        if to_text(a) == to_text(value) then
          set found to true.
        end
      end
      if not found then
        return field + " must be one of: " + param.
      end
    end
    return "".
  end
  if name == "email" then
    if not is_missing(value) then
      if not is_email_shape(to_text(value)) then
        return field + " must be a valid email address".
      end
    end
    return "".
  end
  return "unknown rule: " + name.
end

# Validate `data` (Map[Any, Any]) against `rules`. Returns a Map of field ->
# first error message (empty Map when valid). Pure: never raises on bad
# data; an unknown rule is reported as "unknown rule" under its field.
function validate(data as Map[Any, Any], rules as Map[Any, Any]) as Map[Any, Any]
  let errors be {}.
  for field_key in rules do
    let field be to_text(field_key).
    let rule_list as List[Any] be rules[field_key].
    let value as Any be nil.
    for k in data do
      if to_text(k) == field then
        set value to data[k].
      end
    end
    for r in rule_list do
      let msg be check_rule(field, value, to_text(r)).
      if Strings.length(msg) > 0 then
        if not has_text_key(errors, field) then
          set errors[field] to msg.
        end
      end
    end
  end
  return errors.
end

function has_text_key(m as Map[Any, Any], key as Text) as Bool
  for k in m do
    if to_text(k) == key then
      return true.
    end
  end
  return false.
end

# Validate or raise a "validation" Error carrying the first message and the
# full errors map in the message (JSON) for clients.
function validate_or_fail(data as Map[Any, Any], rules as Map[Any, Any]) as Void
  let errors be validate(data, rules).
  if len(errors) > 0 then
    fail("validation", JSON.encode(errors)).
  end
end

# 422 response helper for a validation error map.
function validation_response(errors as Map[Any, Any]) as WebResponse
  return Web.json(422, {"error": "validation", "fields": errors}).
end

# ---- configuration ---------------------------------------------------------

type Config {
  env as Text,
  host as Text,
  port as Int,
  database as Text,
  secret as Text,
  debug as Bool,
  settings as Map[Any, Any]
}

# Default config suitable for local development. `secret` is replaced by
# load_config when missing (random per process; set APP_SECRET in
# production so sessions survive restarts).
function default_config() as Config
  return Config {
    env: "development",
    host: "127.0.0.1",
    port: 8080,
    database: "app.db",
    secret: Crypto.token(32),
    debug: true,
    settings: {}
  }.
end

# Read configuration from environment variables: APP_ENV, APP_HOST,
# APP_PORT, APP_DATABASE, APP_SECRET, APP_DEBUG. Any value already set in
# `cfg` is overridden only when the environment variable is non-empty.
function apply_env(cfg as Config) as Config
  let envv be System.env_or("APP_ENV", cfg.env).
  if Strings.length(envv) > 0 then
    set cfg.env to envv.
  end
  let hostv be System.env_or("APP_HOST", cfg.host).
  if Strings.length(hostv) > 0 then
    set cfg.host to hostv.
  end
  let portv be System.env_or("APP_PORT", "").
  if Strings.length(portv) > 0 then
    attempt
      set cfg.port to to_int(portv).
    rescue e as Error
      fail("fault", "APP_PORT must be an integer").
    end
  end
  let dbv be System.env_or("APP_DATABASE", cfg.database).
  if Strings.length(dbv) > 0 then
    set cfg.database to dbv.
  end
  let secv be System.env_or("APP_SECRET", "").
  if Strings.length(secv) > 0 then
    set cfg.secret to secv.
  end
  let dbgv be Strings.lower(System.env_or("APP_DEBUG", "")).
  if dbgv == "1" or dbgv == "true" or dbgv == "yes" then
    set cfg.debug to true.
  else if dbgv == "0" or dbgv == "false" or dbgv == "no" then
    set cfg.debug to false.
  end
  set cfg.env to Strings.lower(envv).
  return cfg.
end

function config_get(cfg as Config, key as Text, default as Any) as Any
  for k in cfg.settings do
    if to_text(k) == key then
      return cfg.settings[k].
    end
  end
  return default.
end

function config_set(cfg as Config, key as Text, value as Any) as Void
  set cfg.settings[key] to value.
end

# ---- sessions --------------------------------------------------------------

# Session store: Map[session_id -> Map{sid, data, expires_ms, created_ms}].
# It is in-memory per process; applications that need persistence can
# replace the store with a Database-backed one by reading `App.store`
# through the same functions (see docs/FRAMEWORK.md).
type SessionStore {
  sessions as Map[Any, Any],
  ttl_ms as Int,
  cookie_name as Text,
  secure as Bool
}

function new_session_store() as SessionStore
  return SessionStore {
    sessions: {},
    ttl_ms: 86400000,
    cookie_name: "pooria_sid",
    secure: false
  }.
end

function session_create(store as SessionStore, data as Map[Any, Any]) as Text
  let sid be Crypto.token(32).
  let now be Time.now().
  let rec be {
    "sid": sid,
    "data": data,
    "created_ms": now,
    "expires_ms": now + store.ttl_ms
  }.
  set store.sessions[sid] to rec.
  return sid.
end

function session_lookup(store as SessionStore, sid as Text) as Any
  if Strings.length(sid) == 0 then
    return nil.
  end
  for k in store.sessions do
    if to_text(k) == sid then
      let rec as Map[Any, Any] be store.sessions[k].
      let expires be to_int(to_text(rec["expires_ms"])).
      if Time.now() > expires then
        Collections.remove(store.sessions, k).
        return nil.
      end
      return rec.
    end
  end
  return nil.
end

function session_data(store as SessionStore, sid as Text) as Map[Any, Any]
  let rec be session_lookup(store, sid).
  if type_of(rec) == "Nil" then
    return {}.
  end
  let rmap as Map[Any, Any] be rec.
  let d as Map[Any, Any] be rmap["data"].
  return d.
end

function session_destroy(store as SessionStore, sid as Text) as Void
  if Strings.length(sid) == 0 then
    return.
  end
  for k in store.sessions do
    if to_text(k) == sid then
      Collections.remove(store.sessions, k).
    end
  end
end

# Remove expired sessions; returns how many were dropped.
function session_gc(store as SessionStore) as Int
  let dropped be 0.
  let now be Time.now().
  let doomed be [].
  for k in store.sessions do
    let rec as Map[Any, Any] be store.sessions[k].
    if now > to_int(to_text(rec["expires_ms"])) then
      Collections.push(doomed, k).
    end
  end
  for k in doomed do
    Collections.remove(store.sessions, k).
    set dropped to dropped + 1.
  end
  return dropped.
end

function clock_ms() as Int
  return Time.now().
end

# Cookie value format: sid.expiry.hmac_sha256(secret, sid + "." + expiry).
function sign_session(secret as Text, sid as Text, expires_ms as Int) as Text
  let payload be sid + "." + to_text(expires_ms).
  let mac be Crypto.hmac_sha256(secret, payload).
  return payload + "." + mac.
end

# Verify a signed cookie. Returns "" when invalid, expired or tampered.
function verify_session(secret as Text, cookie_value as Text) as Text
  let parts be Crypto.split_char(cookie_value, ".").
  if len(parts) != 3 then
    return "".
  end
  let sid be to_text(parts[0]).
  let exp be to_text(parts[1]).
  let mac be to_text(parts[2]).
  let expect be Crypto.hmac_sha256(secret, sid + "." + exp).
  if not Crypto.constant_time_equal(mac, expect) then
    return "".
  end
  let exp_ms be 0.
  attempt
    set exp_ms to to_int(exp).
  rescue e as Error
    return "".
  end
  if Time.now() > exp_ms then
    return "".
  end
  return sid.
end

# ---- application -----------------------------------------------------------

type App {
  name as Text,
  config as Config,
  web as WebApp,
  db as Int,
  sessions as SessionStore,
  state as Map[Any, Any],
  routes as List[Any],
  started_ms as Int
}

# Default error handler for framework apps: maps error kinds to HTTP
# statuses, turns "validation" errors into {fields: ...}, and never
# exposes the message of a 5xx error.
function default_app_error(e as Error, req as WebRequest) as WebResponse
  return error_response(e, false).
end

# Create an application: a router, config, session store and an optional
# database connection. Passing an empty `database` leaves `db` at 0 (no
# DB); otherwise the SQLite file is opened and the migrations table is
# ensured.
function create(name as Text, cfg as Config) as App
  let web be Web.router().
  let conn be 0.
  if Strings.length(cfg.database) > 0 then
    set conn to Database.open(cfg.database).
  end
  Web.on_error(web, default_app_error).
  return App {
    name: name,
    config: cfg,
    web: web,
    db: conn,
    sessions: new_session_store(),
    state: {},
    routes: [],
    started_ms: Time.now()
  }.
end

function create_default(name as Text) as App
  return create(name, apply_env(default_config())).
end

function app_use(app as App, middleware as Func) as Void
  Web.add_middleware(app.web, middleware).
end

function app_on_error(app as App, handler as Func) as Void
  Web.on_error(app.web, handler).
end

function app_on_not_found(app as App, handler as Func) as Void
  Web.on_not_found(app.web, handler).
end

# ---- controllers / route registration ---------------------------------------

function build_context(app as App, req as WebRequest) as Map[Any, Any]
  let qparams be Web.query_params(req).
  let parsed as Any be nil.
  let ctype be Strings.lower(Web.header_value(req.headers, "content-type")).
  if Strings.contains(ctype, "json") and Strings.length(req.body) > 0 then
    let d be JSON.decode_or(req.body, {"__invalid_json": true}).
    if type_of(d) == "Map" then
      let dm as Map[Any, Any] be d.
      if has_text_key(dm, "__invalid_json") then
        fail("fault", "request body is not valid JSON").
      end
    end
    set parsed to d.
  else if Strings.contains(ctype, "application/x-www-form-urlencoded") and Strings.length(req.body) > 0 then
    set parsed to JSON.form_decode(req.body).
  end
  if type_of(parsed) == "Nil" then
    set parsed to {}.
  end
  return {
    "app": app,
    "req": req,
    "params": req.params,
    "query": qparams,
    "body": req.body,
    "json": parsed,
    "headers": req.headers
  }.
end

function call_handler(app as App, fn as Func, req as WebRequest) as Any
  let ctx be build_context(app, req).
  let r be fn(ctx).
  return r.
end

# Register a handler that receives a Context: {app, req, params, query,
# body_text, json (Any), state}. Handlers return a WebResponse, a Map
# (sent as 200 JSON) or Text (sent as 200 text/plain); Web.as_response
# performs that coercion.
function add_route(app as App, method as Text, pattern as Text, fn as Func) as Void
  let wrapped be function(req as WebRequest) as Any
    return call_handler(app, fn, req).
  end.
  Web.route(app.web, method, pattern, wrapped).
  Collections.push(app.routes, {"method": Strings.upper(method), "pattern": pattern}).
end

function ctx_json(ctx as Map[Any, Any]) as Map[Any, Any]
  let j as Map[Any, Any] be ctx["json"].
  return j.
end

function ctx_query(ctx as Map[Any, Any]) as Map[Any, Any]
  let q as Map[Any, Any] be ctx["query"].
  return q.
end

function ctx_param(ctx as Map[Any, Any], name as Text) as Text
  let pm as Map[Any, Any] be ctx["params"].
  for k in pm do
    if to_text(k) == name then
      return to_text(pm[k]).
    end
  end
  return "".
end

function ctx_query_get(ctx as Map[Any, Any], name as Text, default as Text) as Text
  let q be ctx_query(ctx).
  for k in q do
    if to_text(k) == name then
      return to_text(q[k]).
    end
  end
  return default.
end

function ctx_app(ctx as Map[Any, Any]) as App
  let a as App be ctx["app"].
  return a.
end

function ctx_req(ctx as Map[Any, Any]) as WebRequest
  let r as WebRequest be ctx["req"].
  return r.
end

function ctx_header(ctx as Map[Any, Any], name as Text) as Text
  let h as Map[Any, Any] be ctx["headers"].
  return Web.header_value(h, name).
end

function get(app as App, pattern as Text, fn as Func) as Void
  add_route(app, "GET", pattern, fn).
end

function post(app as App, pattern as Text, fn as Func) as Void
  add_route(app, "POST", pattern, fn).
end

function put(app as App, pattern as Text, fn as Func) as Void
  add_route(app, "PUT", pattern, fn).
end

function patch(app as App, pattern as Text, fn as Func) as Void
  add_route(app, "PATCH", pattern, fn).
end

function del(app as App, pattern as Text, fn as Func) as Void
  add_route(app, "DELETE", pattern, fn).
end

# REST resource routes: GET /prefix, GET /prefix/:id, POST /prefix,
# PUT /prefix/:id, DELETE /prefix/:id all mapped to the matching callbacks
# in `handlers` (Map with keys list, show, create, update, destroy).
function resource(app as App, prefix as Text, handlers as Map[Any, Any]) as Void
  let base be prefix.
  if Strings.ends_with(base, "/") then
    set base to Strings.slice(base, 0, Strings.length(base) - 1).
  end
  if has_text_key(handlers, "list") then
    let h as Func be handlers["list"].
    get(app, base, h).
  end
  if has_text_key(handlers, "create") then
    let h as Func be handlers["create"].
    post(app, base, h).
  end
  if has_text_key(handlers, "show") then
    let h as Func be handlers["show"].
    get(app, base + "/:id", h).
  end
  if has_text_key(handlers, "update") then
    let h as Func be handlers["update"].
    put(app, base + "/:id", h).
  end
  if has_text_key(handlers, "destroy") then
    let h as Func be handlers["destroy"].
    del(app, base + "/:id", h).
  end
end

# ---- built-in middleware ----------------------------------------------------

# Convert raised framework errors into JSON responses. Without this, the
# Web default error handler returns a generic 500.
function json_errors() as Func
  return function(req as WebRequest, next as Func) as WebResponse
    attempt
      return next(req).
    rescue e as Error
      return error_response(e, false).
    end
  end.
end

# Standard security headers on every response.
function security_mw() as Func
  return function(req as WebRequest, next as Func) as WebResponse
    let resp as WebResponse be next(req).
    set resp.headers["X-Content-Type-Options"] to "nosniff".
    set resp.headers["X-Frame-Options"] to "DENY".
    set resp.headers["Referrer-Policy"] to "no-referrer".
    set resp.headers["Cache-Control"] to "no-store".
    return resp.
  end.
end

# Text form of a Bool ("true"/"false") for JSON-friendly logs and headers.
function bool_text(b as Bool) as Text
  if b then
    return "true".
  end
  return "false".
end

# Add X-Request-Id (from the incoming header or a fresh token) to both the
# request headers map and the response.
function request_id() as Func
  return function(req as WebRequest, next as Func) as WebResponse
    let rid be Web.header_value(req.headers, "x-request-id").
    if Strings.length(rid) == 0 then
      set rid to Crypto.token(16).
    end
    set req.headers["X-Request-Id"] to rid.
    let resp as WebResponse be next(req).
    set resp.headers["X-Request-Id"] to rid.
    return resp.
  end.
end

# Print one line per request with method, path, status and duration.
function logging() as Func
  return function(req as WebRequest, next as Func) as WebResponse
    let t0 be Time.clock().
    let resp as WebResponse be next(req).
    let ms be Time.elapsed(t0) * 1000.0.
    print(req.method + " " + req.path + " " + to_text(resp.status) + " " + to_text(ms) + "ms").
    return resp.
  end.
end

# In-memory fixed-window rate limiter: `limit` requests per `window_ms`
# per client address (or per API key header when present).
function rate_limit(limit as Int, window_ms as Int) as Func
  let buckets as Map[Any, Any] be {}.
  return function(req as WebRequest, next as Func) as WebResponse
    let key be req.remote_host.
    let api be Web.header_value(req.headers, "x-api-key").
    if Strings.length(api) > 0 then
      set key to "key:" + api.
    end
    let now be Time.now().
    let cur as Any be nil.
    for k in buckets do
      if to_text(k) == key then
        set cur to buckets[k].
      end
    end
    if type_of(cur) == "Nil" then
      set buckets[key] to {"count": 1, "reset_ms": now + window_ms}.
      return next(req).
    end
    let rec as Map[Any, Any] be cur.
    let reset_at be to_int(to_text(rec["reset_ms"])).
    if now > reset_at then
      set rec["count"] to 1.
      set rec["reset_ms"] to now + window_ms.
      return next(req).
    end
    let count be to_int(to_text(rec["count"])).
    if count >= limit then
      let retry be to_int(to_text(rec["reset_ms"])) - now.
      let resp be Web.json(429, {"error": "rate_limited", "retry_after_ms": retry}).
      set resp.headers["Retry-After"] to to_text((retry + 999) / 1000).
      return resp.
    end
    set rec["count"] to count + 1.
    return next(req).
  end.
end

# Require a header `name: <value>`.
function require_header(name as Text, value as Text) as Func
  return function(req as WebRequest, next as Func) as WebResponse
    if Web.header_value(req.headers, name) != value then
      return Web.json(403, {"error": "forbidden", "message": "missing or invalid " + name}).
    end
    return next(req).
  end.
end

# Attach the current session to the request params map under "session" and
# "session_id" (safe to read with ctx_param). Creates no session.
function session_middleware(app as App) as Func
  return function(req as WebRequest, next as Func) as WebResponse
    let raw be Web.cookie(req, app.sessions.cookie_name, "").
    let sid be verify_session(app.config.secret, raw).
    let data be {}.
    if Strings.length(sid) > 0 then
      set data to session_data(app.sessions, sid).
    end
    set req.params["session_id"] to sid.
    set req.params["session"] to data.
    return next(req).
  end.
end

# Issue a signed session cookie on the response for `sid`.
function set_session_cookie(app as App, resp as WebResponse, sid as Text, max_age_s as Int) as WebResponse
  let rec be session_lookup(app.sessions, sid).
  let exp be Time.now() + app.sessions.ttl_ms.
  if type_of(rec) != "Nil" then
    let rmap as Map[Any, Any] be rec.
    set exp to to_int(to_text(rmap["expires_ms"])).
  end
  let val be sign_session(app.config.secret, sid, exp).
  let ck be app.sessions.cookie_name + "=" + val + "; Path=/; HttpOnly; SameSite=Lax; Max-Age=" + to_text(max_age_s).
  if app.sessions.secure then
    set ck to ck + "; Secure".
  end
  set resp.headers["Set-Cookie"] to ck.
  return resp.
end

# ---- auth: password records and bearer tokens -------------------------------

# Hash a password for storage (PBKDF2-SHA256, 150000 iterations).
function hash_password(password as Text) as Text
  return Crypto.hash_password_with(password, 150000, 16).
end

function verify_password(password as Text, stored as Text) as Bool
  return Crypto.verify_password(password, stored).
end

# Create a signed bearer token carrying a subject and expiry:
# base64url(payload JSON).hmac_sha256(secret, payload).
function issue_token(secret as Text, subject as Text, ttl_ms as Int) as Text
  let payload be JSON.encode({"sub": subject, "exp": Time.now() + ttl_ms}).
  let p64 be Crypto.base64_encode(payload).
  let mac be Crypto.hmac_sha256(secret, p64).
  return p64 + "." + mac.
end

# Verify a token and return the subject; "" when invalid/expired.
function verify_token(secret as Text, token as Text) as Text
  let dot be Strings.find(token, ".").
  if dot <= 0 then
    return "".
  end
  let p64 be Strings.slice(token, 0, dot).
  let mac be Strings.slice(token, dot + 1, Strings.length(token)).
  let expect be Crypto.hmac_sha256(secret, p64).
  if not Crypto.constant_time_equal(mac, expect) then
    return "".
  end
  let raw be "".
  attempt
    set raw to Crypto.base64_decode(p64).
  rescue e as Error
    return "".
  end
  let d be JSON.decode_or(raw, nil).
  if type_of(d) != "Map" then
    return "".
  end
  let dm as Map[Any, Any] be d.
  let sub be "".
  let exp be 0.
  for k in dm do
    if to_text(k) == "sub" then
      set sub to to_text(dm[k]).
    else if to_text(k) == "exp" then
      set exp to to_int(to_text(dm[k])).
    end
  end
  if Time.now() > exp then
    return "".
  end
  return sub.
end

# Middleware requiring a valid bearer token from `issue_token`; stores the
# subject in req.params["user"].
function auth_middleware(secret as Text) as Func
  return function(req as WebRequest, next as Func) as WebResponse
    let auth be Web.header_value(req.headers, "authorization").
    if not Strings.starts_with(auth, "Bearer ") then
      return Web.json(401, {"error": "unauthorized", "message": "missing bearer token"}).
    end
    let tok be Strings.slice(auth, 7, Strings.length(auth)).
    let sub be verify_token(secret, tok).
    if Strings.length(sub) == 0 then
      return Web.json(401, {"error": "unauthorized", "message": "invalid or expired token"}).
    end
    set req.params["user"] to sub.
    return next(req).
  end.
end

# ---- ORM / models ----------------------------------------------------------

type Model {
  table as Text,
  fields as List[Text],
  primary_key as Text,
  conn as Int
}

# Define a model over a table. `fields` are column names (used for
# whitelisting input and building INSERT/UPDATE statements).
function model(conn as Int, table as Text, fields as List[Any]) as Model
  let names be [].
  for f in fields do
    Collections.push(names, to_text(f)).
  end
  return Model { table: table, fields: names, primary_key: "id", conn: conn }.
end

# Safe identifier check: table/column names are interpolated into SQL only
# after this passes ([A-Za-z_][A-Za-z0-9_]*).
function valid_ident(name as Text) as Bool
  if Strings.length(name) == 0 then
    return false.
  end
  let first be Strings.slice(name, 0, 1).
  if Strings.find("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_", first) < 0 then
    return false.
  end
  let i be 1.
  while i < Strings.length(name) do
    let ch be Strings.slice(name, i, i + 1).
    if Strings.find("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_", ch) < 0 then
      return false.
    end
    set i to i + 1.
  end
  return true.
end

function model_field_names(m as Model) as List[Any]
  let out be [].
  for f in m.fields do
    Collections.push(out, f).
  end
  return out.
end

# Insert a row from a Map of column -> value (values are bound as
# parameters; unknown keys are ignored). Returns the new rowid.
function model_create(m as Model, data as Map[Any, Any]) as Int
  if not valid_ident(m.table) then
    fail("fault", "invalid table name").
  end
  let cols be [].
  let marks be [].
  let params be [].
  for f in m.fields do
    let field be to_text(f).
    if not valid_ident(field) then
      fail("fault", "invalid column name: " + field).
    end
    for k in data do
      if to_text(k) == field then
        Collections.push(cols, field).
        Collections.push(marks, "?").
        Collections.push(params, data[k]).
      end
    end
  end
  if len(cols) == 0 then
    fail("fault", "no model fields supplied").
  end
  let sql be "INSERT INTO " + m.table + " (" + Strings.join(cols, ", ") +
             ") VALUES (" + Strings.join(marks, ", ") + ")".
  let r be Database.exec(m.conn, sql, params).
  return r.last_id.
end

# Fetch one row by primary key, or nil.
function model_find(m as Model, id as Any) as Any
  if not valid_ident(m.table) or not valid_ident(m.primary_key) then
    fail("fault", "invalid identifier").
  end
  let rows be Database.query(m.conn, "SELECT * FROM " + m.table + " WHERE " + m.primary_key + " = ?", [id]).
  if len(rows) == 0 then
    return nil.
  end
  return rows[0].
end

# Fetch all rows, optional " WHERE ... ORDER BY ..." clause (no parameters;
# use model_query for parameterized clauses).
function model_all(m as Model) as List[Any]
  if not valid_ident(m.table) then
    fail("fault", "invalid table name").
  end
  return Database.query(m.conn, "SELECT * FROM " + m.table, []).
end

# Parameterized SELECT with an explicit tail (e.g. "WHERE age > ? ORDER BY name").
function model_query(m as Model, tail as Text, params as List[Any]) as List[Any]
  if not valid_ident(m.table) then
    fail("fault", "invalid table name").
  end
  return Database.query(m.conn, "SELECT * FROM " + m.table + " " + tail, params).
end

# Update whitelisted fields on one row; returns rows changed (0 or 1).
function model_update(m as Model, id as Any, data as Map[Any, Any]) as Int
  if not valid_ident(m.table) or not valid_ident(m.primary_key) then
    fail("fault", "invalid identifier").
  end
  let sets be [].
  let params be [].
  for f in m.fields do
    let field be to_text(f).
    if not valid_ident(field) then
      fail("fault", "invalid column name: " + field).
    end
    for k in data do
      if to_text(k) == field then
        Collections.push(sets, field + " = ?").
        Collections.push(params, data[k]).
      end
    end
  end
  if len(sets) == 0 then
    fail("fault", "no model fields supplied").
  end
  Collections.push(params, id).
  let sql be "UPDATE " + m.table + " SET " + Strings.join(sets, ", ") + " WHERE " + m.primary_key + " = ?".
  let r be Database.exec(m.conn, sql, params).
  return r.changes.
end

function model_delete(m as Model, id as Any) as Int
  if not valid_ident(m.table) or not valid_ident(m.primary_key) then
    fail("fault", "invalid identifier").
  end
  let r be Database.exec(m.conn, "DELETE FROM " + m.table + " WHERE " + m.primary_key + " = ?", [id]).
  return r.changes.
end

function model_count(m as Model) as Int
  if not valid_ident(m.table) then
    fail("fault", "invalid table name").
  end
  let sql be "SELECT COUNT(*) AS n FROM " + m.table.
  return Database.query_int(m.conn, sql, [], "n", 0).
end

# ---- migrations -------------------------------------------------------------

# A migration is a Map {version: Int, name: Text, sql: Text}. `migration`
# builds one; `run_migrations` applies pending ones in version order and
# returns the MigrationOutcome from Database.migrate.
function migration(version as Int, name as Text, sql as Text) as Map[Any, Any]
  return {"version": version, "name": name, "sql": sql}.
end

function run_migrations(conn as Int, migrations as List[Any]) as MigrationOutcome
  return Database.migrate(conn, migrations).
end

function migration_status(conn as Int) as List[Any]
  return Database.applied_migrations(conn).
end

# ---- serving ----------------------------------------------------------------

function run_app_max(app as App, max_requests as Int) as Int
  Web.on_error(app.web, default_app_error).
  let opts be Web.default_options().
  set opts.request_log to false.
  return Web.listen_opts(app.web, app.config.host, app.config.port, opts, max_requests).
end

# Run the app's HTTP server. `max_requests` = 0 runs until stop.
function run_app(app as App) as Int
  return run_app_max(app, 0).
end

# Bind without entering the loop (tests / embedding). Returns the server id.
function start_app(app as App) as Int
  Web.on_error(app.web, default_app_error).
  let opts be Web.default_options().
  set opts.request_log to false.
  return Web.start(app.web, app.config.host, app.config.port, opts).
end

function app_port(app as App) as Int
  return Web.port_of(app.web).
end

# Serve one poll cycle (tests, or a custom loop).
function app_serve_once(app as App, timeout_ms as Int) as Int
  Web.on_error(app.web, default_app_error).
  return Web.serve_once(app.web, timeout_ms).
end

# Dispatch one synthetic raw request (method, target path, headers map,
# body text) through the app without a socket. Returns a Map
# {status, headers, body} for tests.
function app_handle(app as App, method as Text, target as Text, headers as Map[Any, Any], body as Text) as Map[Any, Any]
  let pathpart be target.
  let querypart be "".
  let q be Strings.find(target, "?").
  if q >= 0 then
    set pathpart to Strings.slice(target, 0, q).
    set querypart to Strings.slice(target, q + 1, Strings.length(target)).
  end
  let raw be {
    "method": Strings.upper(method),
    "decoded_path": pathpart,
    "query": querypart,
    "target": target,
    "headers": headers,
    "body": body,
    "remote_host": "127.0.0.1",
    "remote_port": 0,
    "__conn": 0
  }.
  let resp be Web.dispatch(app.web, raw).
  return {"status": resp.status, "headers": resp.headers, "body": resp.body}.
end

# Decode the body of an app_handle result Map (JSON text -> value; empty
# or invalid bodies become an empty Map).
function decode_body(res as Map[Any, Any]) as Map[Any, Any]
  let b be to_text(res["body"]).
  if Strings.length(b) == 0 then
    return {}.
  end
  let d be JSON.decode_or(b, nil).
  if type_of(d) != "Map" then
    return {}.
  end
  let dm as Map[Any, Any] be d.
  return dm.
end

function app_close(app as App) as Void
  Web.close(app.web).
  if app.db != 0 then
    Database.close(app.db).
    set app.db to 0.
  end
end
