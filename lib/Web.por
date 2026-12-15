# Web module: HTTP/1.1 client and server, routing and middleware.
#
# The native engine (ext/web_ext.c) does the I/O: one non-blocking
# poll(2) loop serves many connections, parses requests with hard limits
# and writes responses. This module is the POORIA layer on top: request
# and response records, a router with path parameters, middleware chains,
# redirect following, cookies and JSON helpers.
#
# Client:
#   let r be Web.get("https://example.com").         # follows redirects
#   let r be Web.post_json("http://localhost:8080/api", {"x": 1}).
#   print(r.status, r.body).
# Server:
#   let app be Web.router().
#   Web.get_route(app, "/hello/:name", function(req as WebRequest) as WebResponse
#     return Web.text(200, "hi " + req.params["name"]).
#   end).
#   Web.add_middleware(app, Web.cors("*")).
#   Web.listen(app, "127.0.0.1", 8080).              # blocks until stopped
#
# Limits enforced by the engine: request line 8 KiB, headers 32 KiB,
# body 1 MiB default (configurable with ServerOptions), 256 connections,
# 10 s header timeout, 30 s idle timeout.
#
# Server concurrency model: I/O is multiplexed by poll(2) across all open
# connections, but handlers run synchronously on the single POORIA VM in
# arrival order. A slow handler delays other requests; there is no
# thread pool. This is a deliberate, documented limitation.
#
# Error kinds: "http" (protocol/network), "tls" (TLS), "fault" (args).

use JSON.
use Strings.
use Collections.

native web_http_request(method as Text, url as Text, headers as Map[Any, Any],
                        body as Text, timeout_ms as Int, verify_tls as Bool) as Map[Any, Any].
native web_server(host as Text, port as Int) as Int.
native web_server_port(server as Int) as Int.
native web_server_config(server as Int, max_body as Int, header_timeout_ms as Int, idle_timeout_ms as Int) as Void.
native web_server_close(server as Int) as Void.
native web_stop(server as Int) as Void.
native web_poll(server as Int, timeout_ms as Int) as List[Any].
native web_respond(server as Int, conn_id as Int, status as Int, headers as Map[Any, Any], body as Text) as Bool.
native web_reason(status as Int) as Text.

# ---- records ---------------------------------------------------------------

type HttpResult {
  status as Int,
  status_text as Text,
  headers as Map[Any, Any],
  body as Text,
  url as Text,
  tls as Bool
}

type WebRequest {
  method as Text,
  path as Text,
  query as Text,
  target as Text,
  headers as Map[Any, Any],
  body as Text,
  params as Map[Any, Any],
  remote_host as Text,
  remote_port as Int,
  conn as Int
}

type WebResponse {
  status as Int,
  headers as Map[Any, Any],
  body as Text
}

type RouteEntry {
  method as Text,
  pattern as Text,
  segments as List[Text],
  handler as Func
}

type MiddlewareEntry {
  name as Text,
  handler as Func
}

type WebApp {
  server as Int,
  routes as List[RouteEntry],
  middlewares as List[MiddlewareEntry],
  not_found as Func,
  error_handler as Func,
  log_requests as Bool,
  stop_requested as Bool
}

type ServerOptions {
  max_body as Int,
  header_timeout_ms as Int,
  idle_timeout_ms as Int,
  request_log as Bool
}

# ---- client ----------------------------------------------------------------

# Perform one HTTP request without following redirects. `headers` may be
# nil or a Map[Text, Text]; `body` may be nil or Text. Returns HttpResult.
function request(method as Text, url as Text, headers as Any, body as Any) as HttpResult
  return request_opt(method, url, headers, body, 30000, true).
end

function request_opt(method as Text, url as Text, headers as Any, body as Any,
                     timeout_ms as Int, verify_tls as Bool) as HttpResult
  let h as Map[Any, Any] be headers.
  if type_of(headers) != "Map" then
    set h to {}.
  end
  let b be "".
  if type_of(body) == "Text" then
    set b to to_text(body).
  end
  let r be web_http_request(method, url, h, b, timeout_ms, verify_tls).
  return HttpResult {
    status: to_int(to_text(r["status"])),
    status_text: to_text(r["status_text"]),
    headers: r["headers"],
    body: to_text(r["body"]),
    url: to_text(r["url"]),
    tls: to_text(r["tls"]) == "true"
  }.
end

# GET with redirect following (301/302/303/307/308, up to 5 hops). A
# redirect from https:// to http:// is refused (the 3xx result is
# returned as-is) so credentials never downgrade silently.
function get(url as Text) as HttpResult
  return follow("GET", url, nil, nil, 5).
end

function get_with_headers(url as Text, headers as Map[Any, Any]) as HttpResult
  return follow("GET", url, headers, nil, 5).
end

function post(url as Text, body as Text, content_type as Text) as HttpResult
  let h be {"Content-Type": content_type}.
  return request("POST", url, h, body).
end

function post_json(url as Text, value as Any) as HttpResult
  let h be {"Content-Type": "application/json", "Accept": "application/json"}.
  return request("POST", url, h, JSON.encode(value)).
end

function put(url as Text, body as Text, content_type as Text) as HttpResult
  let h be {"Content-Type": content_type}.
  return request("PUT", url, h, body).
end

function put_json(url as Text, value as Any) as HttpResult
  let h be {"Content-Type": "application/json", "Accept": "application/json"}.
  return request("PUT", url, h, JSON.encode(value)).
end

function del(url as Text) as HttpResult
  return request("DELETE", url, nil, nil).
end

function head(url as Text) as HttpResult
  return request("HEAD", url, nil, nil).
end

function follow(method as Text, url as Text, headers as Any, body as Any, max_hops as Int) as HttpResult
  let current be url.
  let hops be 0.
  let r be request(method, current, headers, body).
  while hops < max_hops and is_redirect(r.status) do
    let loc be header_value(r.headers, "location").
    if len(loc) == 0 then
      return r.
    end
    let next be resolve_location(current, loc).
    if Strings.starts_with(next, "http://") and Strings.starts_with(current, "https://") then
      return r.
    end
    set current to next.
    set hops to hops + 1.
    if r.status == 301 or r.status == 302 or r.status == 303 then
      set r to request("GET", current, headers, nil).
    else
      set r to request(method, current, headers, body).
    end
  end
  return r.
end

function is_redirect(status as Int) as Bool
  return status == 301 or status == 302 or status == 303 or status == 307 or status == 308.
end

# Case-insensitive header lookup; "" when absent.
function header_value(headers as Map[Any, Any], name as Text) as Text
  let want be Strings.lower(name).
  for k in headers do
    if Strings.lower(to_text(k)) == want then
      return to_text(headers[k]).
    end
  end
  return "".
end

function has_key(m as Map[Any, Any], k as Text) as Bool
  for kk in m do
    if to_text(kk) == k then
      return true.
    end
  end
  return false.
end

function resolve_location(base as Text, loc as Text) as Text
  if Strings.starts_with(loc, "http://") or Strings.starts_with(loc, "https://") then
    return loc.
  end
  let origin be origin_of(base).
  if Strings.starts_with(loc, "/") then
    return origin + loc.
  end
  return origin + "/" + loc.
end

function origin_of(url as Text) as Text
  let i be Strings.find(url, "://").
  if i < 0 then
    return url.
  end
  let rest be Strings.slice(url, i + 3, Strings.length(url)).
  let slash be Strings.find(rest, "/").
  if slash < 0 then
    return url.
  end
  return Strings.slice(url, 0, i + 3 + slash).
end

# Decode a JSON response body; raises "fault" on malformed JSON.
function json_body(r as HttpResult) as Any
  return JSON.decode(r.body).
end

# ---- responses -------------------------------------------------------------

function response(status as Int, body as Text) as WebResponse
  return WebResponse { status: status, headers: {}, body: body }.
end

function text(status as Int, body as Text) as WebResponse
  return WebResponse { status: status, headers: {"Content-Type": "text/plain; charset=utf-8"}, body: body }.
end

function html(status as Int, body as Text) as WebResponse
  return WebResponse { status: status, headers: {"Content-Type": "text/html; charset=utf-8"}, body: body }.
end

function json(status as Int, value as Any) as WebResponse
  return WebResponse {
    status: status,
    headers: {"Content-Type": "application/json; charset=utf-8"},
    body: JSON.encode(value)
  }.
end

function redirect(status as Int, location as Text) as WebResponse
  return WebResponse { status: status, headers: {"Location": location}, body: "" }.
end

function no_content() as WebResponse
  return WebResponse { status: 204, headers: {}, body: "" }.
end

function with_header(resp as WebResponse, name as Text, value as Text) as WebResponse
  set resp.headers[name] to value.
  return resp.
end

function with_status(resp as WebResponse, status as Int) as WebResponse
  return WebResponse { status: status, headers: resp.headers, body: resp.body }.
end

function with_cookie(resp as WebResponse, name as Text, value as Text) as WebResponse
  let existing be "".
  if has_key(resp.headers, "Set-Cookie") then
    set existing to to_text(resp.headers["Set-Cookie"]) + "; ".
  end
  set resp.headers["Set-Cookie"] to existing + name + "=" + value + "; Path=/; HttpOnly; SameSite=Lax".
  return resp.
end

# Parse the Cookie request header into Map[Any, Any] (Text -> Text).
function cookies(req as WebRequest) as Map[Any, Any]
  let out be {}.
  let raw be header_value(req.headers, "cookie").
  if len(raw) == 0 then
    return out.
  end
  let parts be Strings.split(raw, ";").
  for p in parts do
    let item be Strings.trim(to_text(p)).
    let eq be Strings.find(item, "=").
    if eq > 0 then
      let k be Strings.trim(Strings.slice(item, 0, eq)).
      let v be Strings.trim(Strings.slice(item, eq + 1, Strings.length(item))).
      set out[k] to v.
    end
  end
  return out.
end

# Value of one cookie from the request, or `default` when absent.
function cookie(req as WebRequest, name as Text, default as Text) as Text
  let c be cookies(req).
  for k in c do
    if to_text(k) == name then
      return to_text(c[k]).
    end
  end
  return default.
end

# ---- middleware ------------------------------------------------------------
# Middleware is function(req as WebRequest, next as Func) as WebResponse.
# Calling next(req) runs the rest of the chain and returns its response;
# a middleware may short-circuit (return without calling next) or modify
# the response afterwards.

# CORS middleware allowing `origin` ("*" or an exact origin).
function cors(origin as Text) as Func
  return function(req as WebRequest, next as Func) as WebResponse
    if req.method == "OPTIONS" then
      let pre be WebResponse { status: 204, headers: {}, body: "" }.
      set pre.headers["Access-Control-Allow-Origin"] to origin.
      set pre.headers["Access-Control-Allow-Methods"] to "GET, POST, PUT, PATCH, DELETE, OPTIONS".
      set pre.headers["Access-Control-Allow-Headers"] to "Content-Type, Authorization".
      set pre.headers["Access-Control-Max-Age"] to "600".
      return pre.
    end
    let resp as WebResponse be next(req).
    set resp.headers["Access-Control-Allow-Origin"] to origin.
    return resp.
  end.
end

# Adds common security headers to every response.
function security_headers() as Func
  return function(req as WebRequest, next as Func) as WebResponse
    let resp as WebResponse be next(req).
    set resp.headers["X-Content-Type-Options"] to "nosniff".
    set resp.headers["X-Frame-Options"] to "DENY".
    set resp.headers["Referrer-Policy"] to "no-referrer".
    return resp.
  end.
end

# Middleware that requires `Authorization: Bearer <token>`.
# `check` is function(token as Text) as Bool.
function bearer_auth(check as Func) as Func
  return function(req as WebRequest, next as Func) as WebResponse
    let auth be header_value(req.headers, "authorization").
    if not Strings.starts_with(auth, "Bearer ") then
      return json(401, {"error": "missing bearer token"}).
    end
    let token be Strings.slice(auth, 7, Strings.length(auth)).
    let ok as Bool be check(token).
    if not ok then
      return json(401, {"error": "invalid token"}).
    end
    return next(req).
  end.
end

# ---- router and application ------------------------------------------------

function default_not_found(req as WebRequest) as WebResponse
  return json(404, {"error": "not found", "path": req.path}).
end

function router() as WebApp
  return WebApp {
    server: 0,
    routes: [],
    middlewares: [],
    not_found: default_not_found,
    error_handler: default_error_handler,
    log_requests: true,
    stop_requested: false
  }.
end

function default_error_handler(e as Error, req as WebRequest) as WebResponse
  return json(500, {"error": "internal server error", "message": e.message}).
end

# Register a route. Pattern segments starting with ":" capture a path
# parameter (req.params["name"]); "*" captures the rest into
# req.params["splat"]. Method "*" matches any method.
function route(app as WebApp, method as Text, pattern as Text, handler as Func) as Void
  let segs be split_path(pattern).
  let entry be RouteEntry { method: Strings.upper(method), pattern: pattern, segments: segs, handler: handler }.
  Collections.push(app.routes, entry).
end

function get_route(app as WebApp, pattern as Text, handler as Func) as Void
  route(app, "GET", pattern, handler).
end

function post_route(app as WebApp, pattern as Text, handler as Func) as Void
  route(app, "POST", pattern, handler).
end

function put_route(app as WebApp, pattern as Text, handler as Func) as Void
  route(app, "PUT", pattern, handler).
end

function delete_route(app as WebApp, pattern as Text, handler as Func) as Void
  route(app, "DELETE", pattern, handler).
end

function add_middleware(app as WebApp, middleware as Func) as Void
  let entry be MiddlewareEntry { name: "mw", handler: middleware }.
  Collections.push(app.middlewares, entry).
end

function on_not_found(app as WebApp, handler as Func) as Void
  set app.not_found to handler.
end

function on_error(app as WebApp, handler as Func) as Void
  set app.error_handler to handler.
end

# Split "/a/b" into ["a", "b"] (empty list for "/").
function split_path(path as Text) as List[Text]
  let out be [].
  let parts be Strings.split(path, "/").
  for p in parts do
    let s be to_text(p).
    if len(s) > 0 then
      Collections.push(out, s).
    end
  end
  return out.
end

# Match a pattern against request path segments. Returns a Map of params,
# or nil when there is no match.
function match_segments(pattern as List[Text], segs as List[Text]) as Any
  let params be {}.
  let i be 0.
  while i < len(pattern) do
    let p be pattern[i].
    if p == "*" then
      let rest be "".
      let j be i.
      while j < len(segs) do
        if j > i then
          set rest to rest + "/".
        end
        set rest to rest + segs[j].
        set j to j + 1.
      end
      set params["splat"] to rest.
      return params.
    end
    if i >= len(segs) then
      return nil.
    end
    if Strings.starts_with(p, ":") then
      let name be Strings.slice(p, 1, Strings.length(p)).
      set params[name] to segs[i].
    else if p != segs[i] then
      return nil.
    end
    set i to i + 1.
  end
  if len(segs) != len(pattern) then
    return nil.
  end
  return params.
end

# Build a WebRequest from the engine's raw request Map.
function to_request(raw as Map[Any, Any], params as Map[Any, Any]) as WebRequest
  return WebRequest {
    method: to_text(raw["method"]),
    path: to_text(raw["decoded_path"]),
    query: to_text(raw["query"]),
    target: to_text(raw["target"]),
    headers: raw["headers"],
    body: to_text(raw["body"]),
    params: params,
    remote_host: to_text(raw["remote_host"]),
    remote_port: to_int(to_text(raw["remote_port"])),
    conn: to_int(to_text(raw["__conn"]))
  }.
end

# Parse the query string into Map[Any, Any] (Text -> Text).
function query_params(req as WebRequest) as Map[Any, Any]
  return JSON.form_decode(req.query).
end

# Parse a JSON request body; raises "fault" on malformed JSON.
function json_request(req as WebRequest) as Any
  return JSON.decode(req.body).
end

# Coerce a handler result into a WebResponse: a WebResponse passes
# through, Text becomes 200 text/plain, a Map becomes 200 JSON.
function as_response(r as Any) as WebResponse
  let t be type_of(r).
  if t == "WebResponse" then
    let w as WebResponse be r.
    return w.
  end
  if t == "Text" then
    return text(200, to_text(r)).
  end
  if t == "Map" then
    return json(200, r).
  end
  if t == "List" then
    return json(200, r).
  end
  return text(200, to_text(r)).
end

function call_middleware(f as Func, req as WebRequest, next as Func) as WebResponse
  let r be f(req, next).
  return as_response(r).
end

# Run the middleware chain from `idx` then the route handler. Handler
# errors are converted to responses by the app's error handler at the end
# of the chain, so middleware that post-processes responses (CORS,
# security headers) also sees error responses.
function run_chain(app as WebApp, idx as Int, req as WebRequest, handler as Func) as WebResponse
  if idx >= len(app.middlewares) then
    attempt
      let r be handler(req).
      return as_response(r).
    rescue e as Error
      let er be app.error_handler(e, req).
      return as_response(er).
    end
  end
  let mw be app.middlewares[idx].
  let next be function(r as WebRequest) as WebResponse
    return run_chain(app, idx + 1, r, handler).
  end.
  return call_middleware(mw.handler, req, next).
end

# Dispatch one raw request through the app: match the route, bind params,
# run middleware, convert handler errors via the error handler.
function dispatch(app as WebApp, raw as Map[Any, Any]) as WebResponse
  let method be to_text(raw["method"]).
  let decoded be to_text(raw["decoded_path"]).
  let segs be split_path(decoded).
  let matched be false.
  let params be {}.
  let handler be app.not_found.
  let allowed be "".
  for entry in app.routes do
    let rte be entry.
    let m be match_segments(rte.segments, segs).
    if type_of(m) == "Map" then
      if (rte.method == method or rte.method == "*") and not matched then
        set matched to true.
        set params to m.
        set handler to rte.handler.
      else if rte.method != method and not matched then
        if len(allowed) > 0 then
          set allowed to allowed + ", ".
        end
        set allowed to allowed + rte.method.
      end
    end
  end
  let req be to_request(raw, params).
  if not matched then
    if len(allowed) > 0 then
      return with_header(json(405, {"error": "method not allowed"}), "Allow", allowed).
    end
    let nr be app.not_found(req).
    return as_response(nr).
  end
  attempt
    return run_chain(app, 0, req, handler).
  rescue e as Error
    let er be app.error_handler(e, req).
    return as_response(er).
  end
end

# ---- server loop -----------------------------------------------------------

function default_options() as ServerOptions
  return ServerOptions { max_body: 1048576, header_timeout_ms: 10000, idle_timeout_ms: 30000, request_log: true }.
end

# Poll the server once, dispatch every ready request, write responses.
# Returns the number of requests handled. Call in a loop (see `listen`).
function serve_once(app as WebApp, timeout_ms as Int) as Int
  let raw_reqs be web_poll(app.server, timeout_ms).
  let count be 0.
  for raw in raw_reqs do
    let rmap as Map[Any, Any] be raw.
    let conn be to_int(to_text(rmap["__conn"])).
    let resp be dispatch(app, rmap).
    if app.log_requests then
      print(to_text(rmap["method"]) + " " + to_text(rmap["decoded_path"]) + " -> " + to_text(resp.status)).
    end
    let ok be web_respond(app.server, conn, resp.status, resp.headers, resp.body).
    set count to count + 1.
  end
  return count.
end

# Bind and run the server until `stop` is called or `max_requests`
# requests have been served (0 = unlimited). Returns the number served.
function listen(app as WebApp, host as Text, port as Int) as Int
  return listen_opts(app, host, port, default_options(), 0).
end

function listen_opts(app as WebApp, host as Text, port as Int, opts as ServerOptions, max_requests as Int) as Int
  set app.server to web_server(host, port).
  web_server_config(app.server, opts.max_body, opts.header_timeout_ms, opts.idle_timeout_ms).
  set app.log_requests to opts.request_log.
  set app.stop_requested to false.
  let served be 0.
  while not app.stop_requested and (max_requests == 0 or served < max_requests) do
    let n be serve_once(app, 100).
    set served to served + n.
  end
  web_server_close(app.server).
  set app.server to 0.
  return served.
end

# Bind the server without entering the loop (for embedding / tests).
function start(app as WebApp, host as Text, port as Int, opts as ServerOptions) as Int
  set app.server to web_server(host, port).
  web_server_config(app.server, opts.max_body, opts.header_timeout_ms, opts.idle_timeout_ms).
  set app.log_requests to opts.request_log.
  set app.stop_requested to false.
  return app.server.
end

function port_of(app as WebApp) as Int
  return web_server_port(app.server).
end

# Ask a running server to stop after the current poll cycle.
function stop(app as WebApp) as Void
  set app.stop_requested to true.
  if app.server != 0 then
    web_stop(app.server).
  end
end

function close(app as WebApp) as Void
  if app.server != 0 then
    web_server_close(app.server).
    set app.server to 0.
  end
end
