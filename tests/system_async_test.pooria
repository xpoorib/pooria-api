# System, Async and JSON/Web pure helpers — run with:  por test tests
use System.
use Async.
use JSON.
use Web.
use Strings.
use Crypto.
use Time.
use Collections.

function expect(cond as Bool, msg as Text) as Void
  if not cond then
    raise "assertion failed: " + msg.
  end
end

# --- System ------------------------------------------------------------------
let plat be System.platform().
let known be ["linux", "macos", "windows", "posix"].
expect(Collections.contains(known, plat), "platform name").
expect(System.pid() > 0, "pid positive").
expect(System.cpu_count() >= 1, "cpu count").
expect(Strings.length(System.cwd()) > 0, "cwd non-empty").
System.set_env("POR_TEST_VAR", "hello").
expect(System.env_or("POR_TEST_VAR", "def") == "hello", "set_env visible").
expect(to_text(System.env("POR_TEST_VAR")) == "hello", "env returns value").
System.unset_env("POR_TEST_VAR").
expect(System.env_or("POR_TEST_VAR", "def") == "def", "unset_env removes").
let r be System.exec(["/bin/sh", "-c", "printf out; printf err >&2; exit 3"]).
expect(r.code == 3, "exec exit code").
expect(r.stdout == "out", "exec stdout").
expect(r.stderr == "err", "exec stderr").
let sh be System.shell("echo hi").
expect(Strings.contains(sh.stdout, "hi"), "shell output").
expect(Time.clock() >= 0.0, "monotonic clock").

# --- Async -------------------------------------------------------------------
let ch be Async.channel(4).
let got be [].
let task be Async.spawn(function() as Any
  Collections.push(got, Async.recv(ch)).
  Collections.push(got, Async.recv(ch)).
  return 7.
end).
Async.send(ch, "a").
Async.send(ch, "b").
let rc be Async.await(task).
expect(rc == 7, "task return value").
expect(len(got) == 2 and to_text(got[0]) == "a" and to_text(got[1]) == "b", "channel order").
expect(Async.channel_size(ch) == 0, "channel drained").

let slow be Async.spawn(function() as Any
  Async.sleep(200).
  return 1.
end).
let fast be Async.spawn(function() as Any
  return 2.
end).
expect(Async.first_done([slow, fast]) == fast, "first_done picks fast task").
expect(Async.await(slow) == 1, "slow completes").

let failing be Async.spawn(function() as Any
  raise "task boom".
  return 0.
end).
let out be Async.await_safe(failing).
expect(not out.ok, "await_safe reports failure").
expect(Strings.contains(out.error, "task boom"), "await_safe error text").

let cancelme be Async.spawn(function() as Any
  let i be 0.
  while i < 1000 and not Async.cancelled() do
    Async.yield_now().
    set i to i + 1.
  end
  return i.
end).
Async.cancel(cancelme).
let ci be Async.await_safe(cancelme).
expect(ci.ok, "cancelled task returns normally").
expect(Async.done(cancelme), "cancelled task done").

expect(Async.run_to_completion(function() as Any
  return 99.
end) == 99, "run_to_completion").

let f1 be function() as Any return 1. end.
let f2 be function() as Any return 2. end.
let f3 be function() as Any return 3. end.
let allr be Async.all([f1, f2, f3]).
expect(len(allr) == 3 and to_int(to_text(allr[2])) == 3, "Async.all order").

let fired be false.
let timer be Async.after(10, function() as Any
  set fired to true.
  return 0.
end).
expect(timer > 0, "timer id assigned").
Async.run().
expect(fired, "timer fired").

let c2 be Async.channel(1).
Async.send(c2, {"k": 5}).
let m as Map[Any, Any] be Async.recv(c2).
expect(to_int(to_text(m["k"])) == 5, "channel carries maps").
Async.close(c2).
expect(Async.channel_closed(c2), "channel closed flag").

# --- JSON --------------------------------------------------------------------
let enc be JSON.encode({"a": 1, "b": [true, nil, "x"]}).
expect(Strings.contains(enc, "\"a\":1"), "json encode object").
let dec as Map[Any, Any] be JSON.decode("{\"a\": 1, \"b\": [true, null, \"x\"]}").
expect(to_int(to_text(dec["a"])) == 1, "json decode int").
let bl as List[Any] be dec["b"].
expect(len(bl) == 3 and to_text(bl[1]) == "nil" or type_of(bl[1]) == "Nil", "json null").
expect(JSON.decode_or("{bad", {"fallback": true}) != nil, "decode_or fallback").
let fb as Map[Any, Any] be JSON.decode_or("{bad", {"fallback": true}).
expect(to_text(fb["fallback"]) == "true", "decode_or value").
expect(Strings.contains(JSON.pretty({"a": 1}), "\n"), "pretty json multiline").

# --- Web pure helpers --------------------------------------------------------
let app be Web.router().
Web.get_route(app, "/users/:id/posts/:pid", function(req as WebRequest) as WebResponse
  let id be to_text(req.params["id"]).
  let pid be to_text(req.params["pid"]).
  return Web.json(200, {"id": id, "pid": pid}).
end).
Web.get_route(app, "/boom", function(req as WebRequest) as WebResponse
  raise "kaput".
  return Web.text(200, "unreachable").
end).
Web.get_route(app, "/plain", function(req as WebRequest) as Any
  return "just text".
end).
Web.add_middleware(app, Web.security_headers()).
Web.add_middleware(app, Web.cors("*")).

function raw_req(method as Text, path as Text, query as Text, headers as Map[Any, Any], body as Text) as Map[Any, Any]
  return {"method": method, "decoded_path": path, "query": query, "target": path,
          "headers": headers, "body": body, "remote_host": "127.0.0.1",
          "remote_port": "1234", "__conn": "0"}.
end

let d1 be Web.dispatch(app, raw_req("GET", "/users/42/posts/9", "", {}, "")).
expect(d1.status == 200, "dispatch matched route").
expect(Strings.contains(d1.body, "\"42\""), "path param id").
expect(Strings.contains(d1.body, "\"9\""), "path param pid").
expect(Web.header_value(d1.headers, "X-Frame-Options") == "DENY", "security header applied").
expect(Web.header_value(d1.headers, "Access-Control-Allow-Origin") == "*", "cors header applied").

let d2 be Web.dispatch(app, raw_req("GET", "/missing", "", {}, "")).
expect(d2.status == 404, "unmatched route 404").
let d3 be Web.dispatch(app, raw_req("DELETE", "/users/1/posts/2", "", {}, "")).
expect(d3.status == 405, "method not allowed 405").
expect(Web.header_value(d3.headers, "Allow") == "GET", "Allow header lists method").

let d4 be Web.dispatch(app, raw_req("GET", "/boom", "", {}, "")).
expect(d4.status == 500, "handler error becomes 500").
expect(Web.header_value(d4.headers, "X-Frame-Options") == "DENY", "security header on error response").

let d5 be Web.dispatch(app, raw_req("GET", "/plain", "", {}, "")).
expect(d5.status == 200 and d5.body == "just text", "plain Text handler coerced to response").

expect(Web.response(404, "x").status == 404, "response status").

let r2 be Web.with_header(Web.text(200, "ok"), "X-Test", "1").
expect(Web.header_value(r2.headers, "x-test") == "1", "case-insensitive header lookup").
let r3 be Web.redirect(302, "/next").
expect(r3.status == 302, "redirect status").
expect(Web.header_value(r3.headers, "location") == "/next", "redirect location").
expect(Web.response(200, "x").status == 200, "response builder").
expect(Web.no_content().status == 204, "no content builder").
expect(Web.html(200, "<p>hi</p>").body == "<p>hi</p>", "html builder").
expect(Web.as_response("hello").status == 200, "as_response text").
let reqmap as Map[Any, Any] be raw_req("GET", "/search", "x=1&y=two%20words", {}, "").
let qp be Web.query_params(Web.to_request(reqmap, {})).
expect(to_text(qp["x"]) == "1", "query param x").
expect(to_text(qp["y"]) == "two words", "query param decoded").
expect(JSON.url_encode_value("a b&c=d") == "a%20b%26c%3Dd", "url encode").
expect(JSON.url_decode_value("a%20b%26c%3Dd") == "a b&c=d", "url decode").
expect(Web.origin_of("https://example.com:8443/a/b?c") == "https://example.com:8443", "origin_of").
expect(Web.resolve_location("http://h/a/b/c", "/x/y") == "http://h/x/y", "resolve abs path").
expect(Web.is_redirect(301) and Web.is_redirect(308) and not Web.is_redirect(200), "is_redirect").
let sp be Web.split_path("/a/b/").
expect(len(sp) == 2 and to_text(sp[0]) == "a" and to_text(sp[1]) == "b", "split_path").
let mm be Web.match_segments(Web.split_path("/files/*"), Web.split_path("/files/a/b.txt")).
let mmm as Map[Any, Any] be mm.
expect(to_text(mmm["splat"]) == "a/b.txt", "splat match").
expect(Web.match_segments(Web.split_path("/a/b"), Web.split_path("/a")) == nil, "segment count mismatch").
let cookies_req be Web.to_request(raw_req("GET", "/", "", {"cookie": "a=1; b=two"}, ""), {}).
expect(Web.cookie(cookies_req, "b", "none") == "two", "cookie helper").
expect(Web.cookie(cookies_req, "zzz", "none") == "none", "cookie default").
let opts be Web.default_options().
expect(opts.max_body == 1048576, "default max body").

# --- Time / strings sanity ---------------------------------------------------
let before be Time.now().
Time.sleep(5).
expect(Time.now() >= before, "time moves forward").
let ri be Crypto.random_int(0, 1).
expect(ri == 0 or ri == 1, "random int range").
expect(Crypto.random_hex(8) != Crypto.random_hex(8), "random hex differs").
print("system_async_test: all assertions passed").
