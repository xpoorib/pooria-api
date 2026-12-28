# POORIA application framework (`lib/App.pooria`)

`App` is an application framework written **in POORIA** on top of three
library modules: `Web` (HTTP server + routing + middleware), `Database`
(SQL) and `Crypto` (password hashing, HMAC, random tokens). The compiler
and VM have no knowledge of `App`; deleting `lib/App.pooria` leaves a working
compiler. An application can use any layer directly (`Web.router()`,
`Database.exec(...)`) and mix in framework helpers as needed.

Typical shape:

```pooria
use App.
use Web.
use Strings.
use Time.

let cfg be App.default_config().
set cfg.database to "app.db".
let app be App.create("my-app", cfg).

App.run_migrations(app.db, [
  App.migration(1, "create users",
    "CREATE TABLE users(id INTEGER PRIMARY KEY, email TEXT UNIQUE NOT NULL, name TEXT NOT NULL, password_hash TEXT NOT NULL)")
]).

let users be App.model(app.db, "users", ["email", "name", "password_hash"]).

App.app_use(app, App.json_errors()).
App.app_use(app, App.security_mw()).
App.app_use(app, App.session_middleware(app)).

App.post(app, "/api/signup", function(ctx as Map[Any, Any]) as Any
  let d be App.ctx_json(ctx).
  App.validate_or_fail(d, {
    "email": ["required", "email"],
    "name": ["required", "maxlen:80"],
    "password": ["required", "minlen:8"]
  }).
  let id be App.model_create(users, {
    "email": to_text(d["email"]),
    "name": to_text(d["name"]),
    "password_hash": App.hash_password(to_text(d["password"]))
  }).
  return Web.json(201, {"id": id}).
end).

App.run_app(app).   # binds cfg.host:cfg.pooriat and serves until stopped
```

## Lifecycle

1. **Config** — `App.default_config()` returns a `Config` with
   development defaults. `App.apply_env(cfg)` overlays `APP_ENV`,
   `APP_HOST`, `APP_PORT`, `APP_DATABASE`, `APP_SECRET`, `APP_DEBUG`.
   `App.create_default(name)` is `create(name, apply_env(default_config()))`.
   **Set `APP_SECRET` (or `cfg.secret`) in production** so signed session
   cookies stay valid across restarts; the default is a random per-process
   token.
2. **Create** — `App.create(name, cfg)` builds a router (`Web.router()`),
   a session store and, when `cfg.database` is non-empty, opens a
   `Database` connection (`app.db`) and installs the default error
   handler.
3. **Schema** — `App.run_migrations(app.db, [App.migration(...), ...])`
   applies pending migrations (idempotent, one transaction each).
4. **Wire** — middleware via `App.app_use`, routes via `App.get/post/put/
   patch/del` or `App.resource`, custom errors via `App.app_on_error`.
5. **Serve** — `App.run_app(app)` blocks in `Web.listen_opts`; for tests
   use `App.app_handle(app, method, target, headers, body)` which
   dispatches a synthetic request through the full stack and returns
   `{status, headers, body}`. `App.app_close(app)` closes the server and
   database.

`app.config.pooriat` / `app.config.host` are read by `run_app`. When `port`
is 0 the OS picks an ephemeral port; `App.app_port(app)` returns it after
`App.start_app(app)`.

## Handlers and the request context

A handler is `function(ctx as Map[Any, Any]) as Any`. `ctx` keys:

| Key | Type | Meaning |
|---|---|---|
| `"app"` | `App` | The application (`App.ctx_app(ctx)`). |
| `"req"` | `WebRequest` | Full request (`App.ctx_req(ctx)`): method, path, query, target, headers, body, params, remote_host/port, conn. |
| `"params"` | `Map[Any, Any]` | Path parameters (`:id`) and splat (`*` → `"splat"`), plus values injected by middleware such as `session_id`, `session`, `user`. Use `App.ctx_param(ctx, "id")` (safe lookup). |
| `"query"` | `Map[Any, Any]` | Parsed query string. `App.ctx_query_get(ctx, "x", "default")`. |
| `"headers"` | `Map[Any, Any]` | Request headers (lower-cased keys). `App.ctx_header(ctx, "authorization")`. |
| `"body"` | `Text` | Raw body. |
| `"json"` | `Map[Any, Any]` | Parsed JSON or form body (`{}` when absent). Raises `fault` (→ 400) on malformed JSON with a JSON content-type. `App.ctx_json(ctx)`. |

Return values are coerced by `Web.as_response`: a `WebResponse` is used
as-is; a `Map` or `List` becomes `200 application/json`; `Text` becomes
`200 text/plain`. Raising an `Error` (e.g. via `App.fail(kind, message)`)
routes to the error handler, which maps kinds to statuses.

### Error kinds ↔ status codes

| Kind | Status | Notes |
|---|---|---|
| `validation` | 422 | Message is JSON from `App.validate`; returned as `{error:"validation", fields:{...}}`. |
| `fault` | 400 | Bad input (e.g. malformed JSON body, bad identifiers). |
| `unauthorized` | 401 | Missing/invalid token or session. |
| `forbidden` | 403 | Policy refusal. |
| `not_found` | 404 | Missing resource. |
| `conflict` | 409 | Uniqueness conflicts. |
| `rate_limited` | 429 | Rate limit. |
| anything else / `internal` | 500 | Message is not exposed (`error_response(e, false)`); `"internal"` is returned with the kind. |

`App.status_of(kind)` is the mapping function. `App.error_response(e, expose)`
builds the JSON response for any `Error`; `expose=true` includes messages
for 5xx (development only).

Because handler errors are caught at the end of the middleware chain, all
middleware (CORS, `security_mw`, `request_id`) post-processes error
responses too.

## Validation

`App.validate(data, rules) as Map[Any, Any]` returns `{}` when valid or a
map of field → first error message. It never raises on bad data and is
pure. `App.validate_or_fail(data, rules)` raises a `validation` error
carrying the JSON-encoded errors map, which the default error handler
renders as 422.

Rules per field (`List[Text]`):

| Rule | Applies to | Meaning |
|---|---|---|
| `required` | any | Not `nil` and not empty Text. |
| `text` | Text | Is Text. |
| `int` | Int/Num/Text | Integer value; Text must match `-?[0-9]+`. |
| `num` | Int/Num | Number. |
| `bool` | Bool | Boolean. |
| `min:N` | numbers/Text | Numeric minimum or text length minimum. |
| `max:N` | numbers/Text | Numeric maximum or text length maximum. |
| `minlen:N` / `maxlen:N` / `len:N` | Text | Exact length bounds. |
| `oneof:a\|b\|c` | any | Value equals one of the alternatives (compared as Text). |
| `email` | Text | Shape check (`a@b.c`, no spaces). |

Absent optional fields skip non-`required` rules. Unknown rules report
`unknown rule: <name>`.

## Sessions & cookies

`app.sessions` is a `SessionStore` (`{sessions, ttl_ms, cookie_name, secure}`).
Sessions live in memory per process; sessions do not survive a restart.
To persist them, replace the store or rebuild `app.sessions` from a
`Database` table at startup using the same functions.

- `App.session_create(store, data) as Text` → random 32-byte id
  (`Crypto.token(32)`), stored with `created_ms` / `expires_ms`.
- `App.session_data(store, sid) as Map` → session data (empty when
  missing/expired).
- `App.session_destroy(store, sid)`, `App.session_gc(store) as Int`.
- The cookie value is **signed**: `sid.expiry_ms.hmac_sha256(secret,
  sid + "." + expiry_ms)`. `App.verify_session(secret, cookie)` checks the
  HMAC in constant time and rejects expired values (returns `""`).
- `App.session_middleware(app)` reads `store.cookie_name` with
  `Web.cookie(req, name, "")`, verifies it, and puts `session_id` and the
  session `session` map into `req.params`.
- `App.set_session_cookie(app, resp, sid, max_age_s)` sets
  `Set-Cookie: name=value; Path=/; HttpOnly; SameSite=Lax; Max-Age=…`
  (`; Secure` when `store.secure` is true).
- `App.session_gc(store)` should be called periodically in long-running
  apps (e.g. from a `Web.serve_once` loop every N cycles).

## Auth

- `App.hash_password(password)` → PBKDF2-HMAC-SHA256, 150 000 iterations,
  16-byte random salt (`Crypto.hash_password_with`).
- `App.verify_password(password, stored)` → constant-time verification.
- `App.issue_token(secret, subject, ttl_ms)` → `base64url(json{sub, exp}).hmac_sha256(secret, p64)`.
- `App.verify_token(secret, token)` → subject or `""` when invalid/expired.
- `App.auth_middleware(secret)` requires `Authorization: Bearer <token>`
  and stores the subject in `req.params["user"]` (read with
  `App.ctx_param(ctx, "user")`). Returns 401 JSON on failure.

Tokens are stateless (no server-side revocation list); combine with
short TTLs or a `users.token_version` column checked in the handler when
revocation is needed.

## Models (ORM)

`App.model(conn, table, fields)` returns a `Model {table, fields,
primary_key: "id", conn}`. `fields` whitelist which columns the helpers
read/write from input maps — unknown keys are ignored. Table and column
names are validated (`[A-Za-z_][A-Za-z0-9_]*`) before being interpolated;
values are always bound parameters.

| Function | SQL |
|---|---|
| `model_create(m, data) as Int` | `INSERT INTO t (cols) VALUES (?,...)`; returns `last_id`. Raises `fault` when no fields are supplied. |
| `model_find(m, id) as Any` | `SELECT * FROM t WHERE pk = ?` → row map or `nil`. |
| `model_all(m) as List` | `SELECT * FROM t`. |
| `model_query(m, tail, params) as List` | `SELECT * FROM t <tail>` with bound params (e.g. `"WHERE age > ? ORDER BY name"`). |
| `model_update(m, id, data) as Int` | `UPDATE t SET col = ?... WHERE pk = ?`; returns rows changed. |
| `model_delete(m, id) as Int` | `DELETE FROM t WHERE pk = ?`; returns rows changed. |
| `model_count(m) as Int` | `SELECT COUNT(*) AS n FROM t`. |

Row maps carry column names as keys; SQLite integers arrive as `Int`,
text as `Text`, NULL as `nil`.

## Migrations

A migration is `{version: Int >= 1, name: Text, sql: Text}` built with
`App.migration(version, name, sql)`. `App.run_migrations(conn, list)`
sorts by version, rejects duplicates, skips already-applied versions, and
runs each in its own transaction, recording it in `_pooria_migrations`
(`version, name, applied_ms`). It returns the `MigrationOutcome
{applied, version}`. `App.migration_status(conn)` lists applied rows.
The CLI equivalent (`por db migrate`) reads `-- @migration <version>
<name>` blocks from a `.sql` file; the SQL text stored in `App.migration`
uses the same schema.

## Middleware reference

| Middleware | Effect |
|---|---|
| `json_errors()` | Catches raised errors and returns `App.error_response(e, false)` JSON. (The app-level `default_app_error` already does this for handlers; `json_errors` also covers middleware that raises before calling `next`.) |
| `security_mw()` | `X-Content-Type-Options: nosniff`, `X-Frame-Options: DENY`, `Referrer-Policy: no-referrer`, `Cache-Control: no-store`. |
| `request_id()` | Reads or generates `X-Request-Id` (`Crypto.token(16)`), echoes it on the response and in `req.headers`. |
| `logging()` | Prints `method path status duration_ms`. |
| `rate_limit(limit, window_ms)` | Fixed-window per `remote_host` (or `x-api-key` when present); 429 with `Retry-After` seconds when exceeded. In-memory state; per process. |
| `require_header(name, value)` | 403 unless the header matches exactly. |
| `session_middleware(app)` | Verifies the signed session cookie; injects `session_id` / `session` into `req.params`. |
| `auth_middleware(secret)` | Verifies a bearer token; injects `user`. |

Middleware signature: `function(req as WebRequest, next as Func) as
WebResponse` — call `next(req)` to continue, or return early to
short-circuit (e.g. 401/429).

## Testing an app without sockets

`App.app_handle(app, method, target, headers, body)` builds a raw request
map and calls `Web.dispatch` on the app's router (middleware included,
error handler included) and returns `{status, headers, body}`. No port is
bound. This is how `tests/stdlib.sh` tests the framework.

```pooria
let r be App.app_handle(app, "POST", "/api/signup",
  {"Content-Type": "application/json"},
  "{\"email\":\"ada@example.com\",\"name\":\"Ada\",\"password\":\"correct-horse\"}").
print(r["status"]).              # 201
let body be App.decode_body(r).  # Map
```

## Limitations (honest list)

- **Sessions are in-memory** and single-process; no shared store or
  cookie encryption (the cookie carries a signed opaque id, not the
  session data, so confidentiality rests on the store being server-side).
- **ORM is a thin helper**, not a full identity map/relationship layer:
  no lazy loading, no relations, no change tracking, no query builder.
  Use `Database.query` with hand-written SQL for joins and aggregates.
- **One SQL backend** (`sqlite`). The backend vtable
  (`ext/db_backend.h`) is ready for PostgreSQL/MySQL implementations, but
  none is shipped.
- **CSRF** tokens are not built in; use `SameSite=Lax` cookies (the
  default), `require_header`, or a custom double-submit middleware.
- **Rate limiting is per-process memory** — not shared across workers.
- **HTTP server is single-threaded cooperative** (poll-based). Handlers
  are synchronous; long handlers block other connections.
- **No TLS termination in the framework** — use `Web`/`Network` TLS
  directly or a reverse proxy.
