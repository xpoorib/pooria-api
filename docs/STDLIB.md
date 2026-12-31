# POORIA standard library — API reference

Every module is ordinary POORIA source in `lib/*.pooria`, embedded into the
`por` binary at build time by `tools/embed.py`. Import with `use Name.`.
Functions are called as `Name.function(...)` after a `use`.

The compiler has no special knowledge of these modules except that `use Name.`
finds them by bare name before installed packages. Removing a module from
`lib/` and rebuilding removes it from the language surface.

The original core modules (`Math`, `Strings`, `Collections`, `IO`, `Files`,
`Time`) are documented in `spec/POORIA.md §10`. This document covers the
ecosystem modules added on top of them: `Crypto`, `JSON`, `Database`,
`Network`, `Web`, `System`, `Async`, `UI` and the application framework
`App`.

Conventions used throughout:

- **Errors** are POORIA `Error` values with a `kind` and `message`. Kinds
  are stable, short strings listed per module; catch with
  `attempt ... rescue e as Error ... end`.
- **Resource handles** are `Int` values allocated by the runtime with a
  per-slot id. A closed/invalid handle raises `fault`.
- **I/O is blocking** unless stated. `Async` is cooperative concurrency on
  one thread, not parallel threads.
- All modules are deterministic unless they call the OS, clock or RNG.

---

## 1. `Crypto`

Cryptographic primitives backed by Mbed TLS 3.6.2 (`vendor/mbedtls`,
Apache-2.0). No algorithm is implemented by POORIA itself.

| Function | Description |
|---|---|
| `sha256(data) as Text` | Hex SHA-256 of the UTF-8/raw bytes of `data`. |
| `sha512(data) as Text` | Hex SHA-512. |
| `sha1(data) as Text` | Hex SHA-1 (legacy compatibility only). |
| `hmac_sha256(key, data) as Text` | Hex HMAC-SHA256. |
| `hmac_sha512(key, data) as Text` | Hex HMAC-SHA512. |
| `constant_time_equal(a, b) as Bool` | Timing-safe comparison of equal-length strings. |
| `pbkdf2(password, salt, iterations, out_bytes) as Text` | Hex PBKDF2-HMAC-SHA256. |
| `hash_password(password) as Text` | `pbkdf2-sha256$150000$<salt hex>$<hash hex>` (150k iterations, 16-byte salt). |
| `hash_password_with(password, iterations, salt_bytes) as Text` | Custom work factor (min 10 000 iterations, salt 8..64 bytes). |
| `verify_password(password, stored) as Bool` | Verifies a stored hash; never raises on malformed input. |
| `aes_encrypt(key_hex, nonce_hex, plaintext, aad) as Map` | AES-256-GCM. Returns `{ciphertext, tag, nonce, aad}` (hex). |
| `aes_decrypt(key_hex, nonce_hex, ciphertext_hex, tag_hex, aad) as Text` | Verifies tag and decrypts; raises `crypto` on tampering. |
| `chacha_encrypt(key_hex, nonce_hex, plaintext, aad) as Map` | ChaCha20-Poly1305. |
| `chacha_decrypt(key_hex, nonce_hex, ciphertext_hex, tag_hex, aad) as Text` | Verify + decrypt. |
| `random_hex(n) as Text` | `n` bytes from the OS CSPRNG, hex. |
| `random_int(lo, hi) as Int` | Uniform CSPRNG integer in `[lo, hi]`. |
| `token(bytes) as Text` | URL-safe (base64url, unpadded) random token; `bytes` 16..128. |
| `new_nonce() as Text` | 12-byte GCM nonce, 24 hex chars. |
| `new_key() as Text` | 32-byte key, 64 hex chars. |
| `bytes_raw(n) as Text` | `n` raw random bytes as a POORIA Text. |
| `base64_encode(data) as Text` / `base64_decode(text) as Text` | Standard base64. |
| `hex_encode(data) as Text` / `hex_decode(hex) as Text` | Lowercase hex. |
| `sign(private_key_pem, data) as Text` | ECDSA/RSA signature (base64), requires PKCS#8/EC key. |
| `verify(public_key_pem, data, signature_b64) as Bool` | Verify a signature. |
| `seal(key_hex, plaintext, aad) as Map` | AEAD encrypt with a fresh nonce; returns `{nonce, ciphertext, tag, aad}`. |
| `open(key_hex, sealed) as Text` | Decrypt a value produced by `seal`. |

Error kind: `"crypto"` for primitive failures, `"fault"` for bad arguments.

## 2. `JSON`

JSON codec (`src/json.c`) plus URL/form encoding.

| Function | Description |
|---|---|
| `encode(v) as Text` | Compact JSON. Objects are `Map`; records serialise as objects of their fields; `nil` → `null`. |
| `pretty(v) as Text` | 2-space indented JSON. |
| `decode(text) as Any` | Parse strict JSON. Raises `"fault"` with byte offset on error. |
| `decode_or(text, default) as Any` | Parse or return `default`. |
| `is_valid(text) as Bool` | True when `text` parses. |
| `url_encode_value(text) as Text` | RFC 3986 percent-encoding (`space` → `%20`). |
| `url_decode_value(text) as Text` | Percent-decoding (`+` → space). |
| `form_encode(fields) as Text` | `application/x-www-form-urlencoded`. |
| `form_decode(text) as Map` | Decode `a=1&b=2` to a Map. |
| `split_on(t, sep) as List` | Split on a multi-character separator. |

Numbers round-trip as `Int` when integral and in range, otherwise `Num`.
Malformed JSON never crashes; depth is bounded (64).

## 3. `Database`

SQL via a backend vtable (`ext/db_backend.h`); the shipped backend is
embedded SQLite 3.55.0 (`vendor/sqlite`). All value binding is
parameterised — values are never interpolated into SQL.

| Function | Description |
|---|---|
| `open(dsn) as Int` | Open a connection handle. `":memory:"` or a file path. Raises `"db"`. |
| `close(conn) as Void` | Close the handle (idempotent). |
| `backend() as Text` | `"sqlite"` (or whatever backend is compiled in). |
| `exec(conn, sql, params) as DbResult` | INSERT/UPDATE/DELETE/DDL. Returns `{changes, last_id}`. |
| `exec_simple(conn, sql) as DbResult` | `exec` with no parameters. |
| `query(conn, sql, params) as List` | SELECT → rows as `Map[Text, Any]`. |
| `query_simple(conn, sql) as List` | `query` with no parameters. |
| `query_text(conn, sql, params, column, default) as Text` | First row's column as Text. |
| `query_int(conn, sql, params, column, default) as Int` | First row's column as Int. |
| `prepare(conn, sql) as Int` | Prepare a statement handle. |
| `bind(stmt, index, value) as Void` | Bind a positional parameter (1-based). |
| `bind_named(stmt, name, value) as Void` | Bind a named parameter. |
| `step(stmt) as Bool` | Advance: true when a row is available. |
| `row(stmt) as Map` | Current row as a Map. |
| `reset(stmt) as Void` / `close_stmt(stmt) as Void` | Reset / finalize. |
| `fetch_all(stmt) as List` | Step to completion and return all rows. |
| `query_prepared(conn, sql, params) as List` | Prepare + bind + fetch + close. |
| `exec_prepared(conn, sql, params) as DbResult` | Prepare + bind + step + close. |
| `begin(conn) as Void` / `commit(conn) as Void` / `rollback(conn) as Void` | Transaction control. |
| `transaction(conn, body as Func) as Any` | Runs `body()` in a transaction; commits on return, rolls back on raise. |
| `tables(conn) as List` | `{name, sql}` rows from `sqlite_master`. |
| `columns(conn, table) as List` | `PRAGMA table_info` rows. |
| `table_exists(conn, table) as Bool` | Does the table exist. |
| `version(conn) as Int` | Highest applied migration version. |
| `init_migrations(conn) as Void` | Create `_pooria_migrations` if missing. |
| `migrate(conn, migrations) as MigrationOutcome` | Apply migrations `{version, name, sql}` in order, skipping applied ones; each in its own transaction; returns `{applied, version}`. Raises `"db"` on duplicate versions or SQL errors (the failed migration's transaction is rolled back). |
| `applied_migrations(conn) as List` | Rows from `_pooria_migrations`. |

Types: `DbResult { changes as Int, last_id as Int }`,
`DbTxnResult { ok as Bool, error as Text }`,
`MigrationOutcome { applied as Int, version as Int }`.

Error kind: `"db"`; the message is the engine's error text.

See also §10 `PooriaDB` — the independent, non-SQLite engine module.

## 4. `Network`

Sockets with timeouts (no blocking forever). Handles are `Int`.

| Function | Description |
|---|---|
| `tcp_connect(host, port) as Int` | Connect with a 10 s timeout. |
| `tcp_connect_timeout(host, port, timeout_ms) as Int` | Connect with explicit timeout. |
| `send(handle, data) as Int` | Send all bytes; returns bytes written. |
| `recv(handle, max_bytes, timeout_ms) as RecvResult` | `{kind: "data"|"eof"|"timeout", data}`. |
| `request_text(host, port, data, timeout_ms) as Text` | Connect, send, read to EOF/timeout, close. |
| `close(handle) as Void` / `set_timeout(handle, ms) as Void` | Lifecycle / socket timeout. |
| `peer_addr(handle) as Address` / `local_addr(handle) as Address` | `{host, port}`. |
| `tcp_listen(host, port) as Int` | Listen (port 0 = ephemeral; read `local_addr`). |
| `tcp_listen_backlog(host, port, backlog) as Int` | Listen with a backlog. |
| `accept(listener, timeout_ms) as Any` | Connection handle or `nil` on timeout. |
| `udp_bind(host, port) as Int` | Bind a UDP socket. |
| `udp_send(handle, host, port, data) as Int` | Send a datagram. |
| `udp_recv(handle, max_bytes, timeout_ms) as Datagram` | `{kind, data, host, port}`. |
| `resolve(host) as List` / `resolve_one(host) as Text` | DNS via `getaddrinfo`. |
| `tls_connect(host, port) as Int` | TLS client, certificate verification ON (CA from `SSL_CERT_FILE`/`SSL_CERT_DIR` or system paths). |
| `tls_connect_opt(host, port, timeout_ms, verify) as Int` | Explicit timeout/verification. |
| `tls_connect_insecure(host, port) as Int` | `verify=false` — local development only. |
| `tls_listen(host, port, cert_pem, key_pem) as Int` | TLS server listener. |
| `tls_accept(listener, timeout_ms) as Any` | Accept a TLS connection. |
| `tls_info(handle) as TlsInfo` | `{protocol, cipher, verified, peer_subject}`. |

Types: `Address {host, port}`, `RecvResult {kind, data}`,
`Datagram {kind, data, host, port}`, `Resolved {address, family}`,
`TlsInfo {protocol, cipher, verified, peer_subject}`.

Error kinds: `"net"`, `"tls"`, `"dns"`, `"fault"`.

## 5. `Web`

HTTP/1.1 client and server engine on top of `Network` (client supports
`http://` and `https://` through Mbed TLS; the server is `poll(2)`-based,
single-threaded, keep-alive).

### Client

| Function | Description |
|---|---|
| `request(method, url, headers, body) as HttpResult` | One request (no redirect following). 30 s timeout, TLS verified. |
| `request_opt(method, url, headers, body, timeout_ms, verify_tls) as HttpResult` | Explicit timeout/verification. |
| `get(url)` / `get_with_headers(url, headers)` | GET. |
| `post(url, body, content_type)` / `post_json(url, value)` | POST text / JSON. |
| `put(...)` / `put_json(...)` / `del(url)` / `head(url)` | Other methods. |
| `follow(method, url, headers, body, max_hops)` | Follow 3xx redirects (explicit hop limit). |
| `is_redirect(status) as Bool` | 301/302/303/307/308. |
| `header_value(headers, name) as Text` | Case-insensitive lookup in a headers Map. |
| `has_key(m, k) as Bool` | Key membership without raising. |
| `json_body(r as HttpResult) as Any` | Decode the response body as JSON. |

`HttpResult { status as Int, status_text as Text, headers as Map, body as Text, url as Text, tls as Bool }`.

### Server & routing

| Function | Description |
|---|---|
| `router() as WebApp` | New routing table + middleware chain. |
| `get_route/post_route/put_route/delete_route(app, pattern, handler)` | Register handlers. Patterns use `:name` params and `*` splat. `route(app, method, pattern, handler)` is generic. |
| `add_middleware(app, mw) as Void` | Middleware `function(req, next) as WebResponse`. |
| `on_not_found(app, handler)` / `on_error(app, handler)` | Custom 404 and error handlers. |
| `dispatch(app, raw) as WebResponse` | Match a raw request map through middleware and handler (errors → error handler). |
| `serve_once(app, timeout_ms) as Int` | Poll once, dispatch ready requests, write responses; returns count. |
| `listen(app, host, port) as Int` | Bind + serve until `stop` (blocking). |
| `listen_opts(app, host, port, opts, max_requests) as Int` | Serve `max_requests` (0 = unlimited). |
| `start(app, host, port, opts) as Int` | Bind without looping (port 0 picks ephemeral; `port_of(app)`). |
| `port_of(app) as Int` / `stop(app) as Void` / `close(app) as Void` | Port lookup, stop request, close. |

Request/response helpers:

| Function | Description |
|---|---|
| `response(status, body)` / `text(status, body)` / `html(status, body)` | Build `WebResponse`. |
| `json(status, value)` / `redirect(status, location)` / `no_content()` | Common responses. |
| `with_header(resp, name, value)` / `with_status(resp, status)` / `with_cookie(resp, name, value)` | Copy/modify responses. |
| `query_params(req) as Map` | Parsed query string. |
| `json_request(req) as Any` | Parse the JSON body (raises `"fault"` on bad JSON). |
| `cookies(req) as Map` / `cookie(req, name, default) as Text` | Parse the `Cookie` header. |
| `as_response(r) as WebResponse` | Coerce a handler return (WebResponse/Text/Map/List) to a response. |
| `cors(origin) as Func` / `security_headers() as Func` / `bearer_auth(check) as Func` | Built-in middleware. |

Middleware that post-processes responses (CORS, security headers) now also
sees responses produced by the error handler, because handler errors are
converted at the end of the middleware chain.

Types: `WebRequest {method, path, query, target, headers, body, params, remote_host, remote_port, conn}`,
`WebResponse {status, headers, body}`, `ServerOptions {max_body, header_timeout_ms, idle_timeout_ms, request_log}`,
`RouteEntry`, `MiddlewareEntry`, `WebApp`.

Server limits: request line 8 KiB, headers 32 KiB, body 1 MiB default
(configurable via `web_server_config`), 256 concurrent connections.
The handler runs synchronously on the VM thread: many connections are
multiplexed, handler execution is not parallel. This is documented, not
hidden.

Error kinds: `"http"` (protocol/network), `"tls"`, `"fault"`.

## 6. `System`

Environment, arguments, host info, and child processes (fork + execvp, no
shell).

| Function | Description |
|---|---|
| `args() as List` / `program_name() as Text` | Arguments passed after the script path (`por run f.pooria a b` → `a`, `b`). |
| `env(name) as Any` / `env_or(name, default) as Text` | `nil` when unset, or the value / default. |
| `has_env(name) as Bool` | Set and non-empty. |
| `set_env(name, value)` / `unset_env(name)` | Process environment. |
| `env_all() as Map` | Whole environment. |
| `platform() as Text` | `"linux"`, `"macos"`, `"windows"`, `"bsd"`, `"posix"`. |
| `arch() as Text` | `"x86_64"`, `"arm64"`, `"x86"`, `"arm"`, `"riscv"`, `"unknown"`. |
| `pid() as Int` / `cwd() as Text` / `chdir(path)` / `hostname() as Text` / `cpu_count() as Int` | Process/OS info. |
| `exec(argv) as ExecResult` / `exec_opts(argv, opts) as ExecResult` | Run a child with captured stdout/stderr and a timeout (default 30 s). `opts`: `{timeout_ms, stdin, cwd, env}`. |
| `spawn(argv) as Int` | Start a background child, returns its PID. |
| `wait(pid) as WaitResult` / `wait_for(pid, timeout_ms) as WaitResult` | Poll a child. |
| `shell(command) as ExecResult` | `exec(["/bin/sh","-c",command])` convenience (POSIX). |
| `run(exe) as Text` | stdout of `exec([exe])`. |

Types: `ExecResult {ok as Bool, code as Int, stdout as Text, stderr as Text}`,
`WaitResult {done as Bool, code as Int}`.

Error kinds: `"system"`, `"fault"`.

## 7. `Async`

Cooperative task scheduler (`ext/async_ext.c`): one VM, one OS thread,
deterministic scheduling. A task runs until it suspends (sleep, yield,
blocking channel op, await).

| Function | Description |
|---|---|
| `spawn(f as Func) as Int` | Start `f()` as a task; returns a task id. |
| `spawn_args(f, args as List) as Int` | Start `f(args...)`. |
| `await(id) as Any` | Park the current task until `id` finishes; returns its result or re-raises its error. |
| `await_safe(id) as TaskOutcome` | Like `await` but returns `{ok, value, error}` instead of raising. |
| `sleep(ms) as Void` / `yield_now() as Void` | Suspension points. |
| `after(ms, f as Func) as Int` | Schedule a timer callback; returns an incrementing timer id (the task runs as its own task when due). |
| `status(id) as Text` / `done(id) as Bool` / `cancel(id) as Void` / `cancelled(id) as Bool` | Task state. |
| `detach(id) as Void` / `release(id) as Void` | Forget a finished task / free its record. |
| `channel(cap as Int) as Int` | Buffered channel handle. |
| `send(ch, v) as Void` / `recv(ch) as Any` / `try_recv(ch) as Any` | Channel ops (`try_recv` returns nil when empty). |
| `close(ch) as Void` / `channel_closed(ch) as Bool` / `channel_size(ch) as Int` | Channel lifecycle. |
| `run() as Int` / `step() as Int` / `run_to_completion(f as Func) as Any` | Drive the scheduler explicitly: `run` drains all runnable tasks and returns the number of task quanta executed; `step` advances one task and returns 1 (0 when idle); `run_to_completion(f)` spawns `f` and awaits it. |
| `stats() as AsyncStats` / `deadlocked() as Bool` | `{spawned, completed, failed, cancelled, running, pending}`. |
| `all(fns as List) as List` | Run all functions concurrently, return results in order. |
| `first_done(ids as List) as Int` | Task id of the first task (from a list of task ids) to finish. Returns -1 on an empty list or when all remaining tasks are deadlocked. |

`TaskOutcome { ok as Bool, value as Any, error as Text }`.

This is real task-level concurrency (an event loop for timers/channels),
**not** parallel threads. CPU-bound work does not speed up, a task that
never yields blocks everyone, and blocking I/O natives do not yield.
Cancellation is cooperative: a cancelled task stops at its next suspension
point (an `await` on it raises `"cancelled"`).

## 8. `UI`

Toolkit with a real terminal rendering backend (`ext/ui_ext.c`): a widget
tree rendered to a character grid with box-drawing borders, focus markers
and optional ANSI colour.

| Function | Description |
|---|---|
| `create(title) as Int` | Create a UI tree (root vertical box). Returns handle. |
| `root(tree) as Int` | Node id for the root (0 also means "current root", i.e. the top modal). |
| `close(tree) as Void` | Free the tree. |
| `box(tree, parent, opts) as Int` | Container. `opts`: `{border: Bool, pad: Int, horizontal: Bool, id: Text}`. |
| `text(tree, parent, label) as Int` / `text_opts(...)` | Wrapped text. |
| `button(tree, parent, label) as Int` / `button_opts(..., opts)` | Button; `opts`: `{action, id}`. |
| `input(tree, parent, value, opts) as Int` | Editable input; `opts`: `{placeholder, id}`. |
| `spacer(tree, parent) as Int` | Blank line. |
| `progress(tree, parent, percent) as Int` | Progress bar. |
| `set_value(tree, node, key, value)` | Set `text` / `value` / `placeholder` / `percent`. |
| `get(tree, node, key) as Any` | Read a node value. |
| `find(tree, id) as Int` | Node serial by `id` option (0 when not found). |
| `clear(tree)` / `focus(tree, node)` / `focused(tree) as Int` | Focus/edit state. |
| `size(tree, width, height)` / `ansi(tree, enabled)` | Dimensions and ANSI colour toggle. |
| `render(tree) as Text` | Render to stdout and return the text. |
| `render_to(tree, path) as Text` | Render to a file. |
| `snapshot(tree, width) as Text` | Rendered grid as text without printing (tests, diffing). |
| `modal_push(tree, title) as Int` / `modal_pop(tree)` / `modal_depth(tree) as Int` | Modal stack; nodes with parent 0 go into the top modal. |
| `pump(tree) as List[UiEvent]` | Non-blocking stdin key events (empty when not a TTY). |
| `edit_input(tree, node, ev as UiEvent) as Text` | Apply a key event to an input. |

Types: `UiEvent {kind, key}`, `UiTheme`.

The renderer is a terminal/character-grid backend. There is no graphical
(windowed) backend; the widget tree and rendering model are isolated in
`ext/ui_ext.c` behind `ui_*` natives so another backend can be added.

## 9. `App` (application framework)

See `docs/FRAMEWORK.md` for the guide; the module reference lists:

- **Configuration**: `Config`, `default_config()`, `apply_env(cfg)`,
  `config_get(cfg, key, default)`, `config_set(cfg, key, value)`.
- **Application**: `App`, `create(name, cfg)`, `create_default(name)`,
  `app_use`, `run_app`, `run_app_max`, `start_app`, `app_serve_once`,
  `app_handle`, `app_close`, `app_port`.
- **Routing/controllers**: `get/post/put/patch/del`, `add_route`,
  `resource(app, prefix, handlers)`, `ctx_json`, `ctx_query`,
  `ctx_query_get`, `ctx_param`, `ctx_app`, `ctx_req`, `ctx_header`.
- **Middleware**: `json_errors`, `security_mw`, `request_id`, `logging`,
  `rate_limit`, `require_header`, `session_middleware`.
- **Errors**: `fail(kind, message)`, `status_of(kind)`,
  `error_response(e, expose)`.
- **Validation**: `validate(data, rules)`, `validate_or_fail`,
  `validation_response`, `check_rule`, `is_email_shape`.
- **Sessions**: `SessionStore`, `new_session_store`, `session_create`,
  `session_lookup`, `session_data`, `session_destroy`, `session_gc`,
  `sign_session`, `verify_session`, `set_session_cookie`.
- **Auth**: `hash_password`, `verify_password`, `issue_token`,
  `verify_token`, `auth_middleware`.
- **ORM/models**: `Model`, `model`, `model_create`, `model_find`,
  `model_all`, `model_query`, `model_update`, `model_delete`,
  `model_count`, `valid_ident`.
- **Migrations**: `migration(version, name, sql)`, `run_migrations`,
  `migration_status`.
- **Helpers**: `decode_body`, `bool_text`, `has_text_key`.

## 10. `PooriaDB` (experimental)

Bindings for the standalone PooriaDB engine (own storage, WAL and SQL
executor — **not SQLite**). Full reference, build options, handle/GC/
concurrency semantics and the honest limitations live in
[docs/POORIADB.md](POORIADB.md); this section is the function index.

| Function | Signature | Notes |
|---|---|---|
| `open` | `(path: Text) -> Int` | plain file path; creates if missing; `db` on failure (incl. busy) |
| `close` | `(handle: Int) -> Void` | checkpoint + release lock; `fault` on stale/double close |
| `execute` | `(handle, sql: Text, params: List[Any]) -> Map` | one or more statements, no rows; returns `{"ok": true}` |
| `execute_simple` | `(handle, sql: Text) -> Map` | without parameters |
| `query` | `(handle, sql: Text, params: List[Any]) -> List[Map]` | exactly one statement; rows keyed by column name |
| `query_simple` | `(handle, sql: Text) -> List[Map]` | without parameters |
| `begin` / `commit` / `rollback` | `(handle) -> Void` | explicit transactions (SQL `BEGIN`/`COMMIT`/`ROLLBACK`) |
| `version` | `() -> Text` | engine version; probe that the extension is built in |

Native declarations: `pdb_open`, `pdb_close`, `pdb_exec`, `pdb_query`,
`pdb_version` (registered only when `POR_POORIADB=1`). Error kinds:
`db` (engine) and `fault` (handles/arguments). `?` parameters bind
nil/bool/int/num/text positionally.

**Not API-compatible with `Database`**: no prepared statements, no
`DbResult`/rowid reporting, no DSN forms or `:memory:`, strict column
types, one connection per file. `Database` (SQLite) is unchanged.

## 11. Build-time options

| Make variable | Default | Effect |
|---|---|---|
| `POR_SQLITE` | `1` | Build the embedded SQLite backend (`-DPOR_EXT_SQLITE`). `0` drops `libsqlite3`; `Database` and `por db` raise/exit with a clear message. |
| `POR_TLS` | `1` | Build Mbed TLS (`-DPOR_EXT_TLS`); `0` drops TLS from `Crypto`/`Network`/`Web` (http only). |
| `POR_POORIADB` | `1` (POSIX), `0` (Windows) | Build the vendored PooriaDB engine + `ext/pooriadb_ext.c` (`-DPOR_EXT_POORIADB`); `0` drops the `PooriaDB` natives (module skips its tests). Requires `make clean` when toggled. |

The filesystem extension is always built (`-DPOR_EXT_FS`); the compiler
core's own `Files` natives remain available regardless.

## 12. Vendored dependencies

| Library | Version | License | Location |
|---|---|---|---|
| SQLite | 3.55.0 (amalgamation) | Public Domain | `vendor/sqlite/` |
| Mbed TLS | 3.6.2 | Apache-2.0 | `vendor/mbedtls/` |
| PooriaDB | 0.1.0 (engine @ `d0640e6`, one local fix) | see upstream | `vendor/pooriadb/` |

Mbed TLS is not modified except its configuration header
(`ext/mbedtls_cfg/mbedtls_config.h`), which enables exactly the cipher
suites, hashes, AEAD modes and key exchanges the `Crypto`/`Network`/`Web`
modules expose. The PooriaDB snapshot carries one marked local fix in
`schema.c` (primary-key state on catalog load) — see
`vendor/pooriadb/README.md` and [POORIADB.md](POORIADB.md).
