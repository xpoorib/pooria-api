# POORIA ecosystem — security notes

Scope: the native extension layer (`ext/*.c`), the ecosystem stdlib modules
(`lib/*.pooria`) and the SDK commands (`src/sdk.c`). The language core's
package-manager threat model lives in `docs/package-security.md`.

This document records what the implementation actually does. Where a
protection is absent it says so.

## Cryptography

**Nothing is implemented by POORIA itself.** All primitives come from
Mbed TLS 3.6.2 (Apache-2.0, `vendor/mbedtls`), built with a reduced
configuration (`ext/mbedtls_cfg/mbedtls_config.h`) that enables only the
cipher suites, hashes, AEAD modes and key exchanges the `Crypto` module
exposes. Randomness comes from Mbed TLS's CTR-DRBG seeded by the platform
entropy source (`mbedtls_entropy`).

| Primitive | Implementation | Notes |
|---|---|---|
| SHA-1/256/512, HMAC | Mbed TLS | SHA-1 is exposed only for legacy compatibility. |
| PBKDF2-HMAC-SHA256 | Mbed TLS | `Crypto.hash_password` uses 150 000 iterations, 16-byte random salt, `pbkdf2-sha256$iters$salt$hash` format. |
| AES-256-GCM | Mbed TLS | 12-byte nonce, 16-byte tag; AAD supported. Tag mismatch raises `crypto`. |
| ChaCha20-Poly1305 | Mbed TLS | Same interface as AES-GCM. |
| CSPRNG | Mbed TLS CTR-DRBG + platform entropy | `random_hex`, `random_int` (rejection sampling), `token` (base64url, unpadded). |
| Constant-time compare | `mbedtls_ct_memcmp` | Used for HMAC/token comparison (`Crypto.constant_time_equal`, session verification, token verification, password verification). |
| ECDSA/RSA sign/verify | Mbed TLS PK | Requires PEM keys; not exercised by the test-suite without keys. |

Password verification (`Crypto.verify_password`) parses the stored string
defensively and returns `false` on malformed input instead of raising;
iteration counts below 10 000 are rejected when hashing and treated as
invalid when verifying.

**Not provided**: key derivation other than PBKDF2, asymmetric encryption,
certificate generation/management APIs. **Not verified**: constant-time
behaviour of the whole password-verification path is inherited from Mbed
TLS; the POORIA layer adds only a constant-time final comparison.

## TLS

- `Network.tls_connect` and `Web` https requests verify certificates by
  default (CA bundle from `SSL_CERT_FILE` / `SSL_CERT_DIR` or system
  paths). `tls_connect_insecure` / `verify=false` exist for local
  development and are named to make misuse visible.
- `tls_listen` takes PEM cert/key text; no key files are created by the
  toolchain.
- TLS 1.2+/1.3 depends on the Mbed TLS config; the config file lists the
  enabled protocol versions.

## SQL injection

- All `Database.*` value paths bind parameters (prepared statements in
  SQLite). Values are never concatenated into SQL by the library.
- The application framework's model helpers interpolate **table and
  column names only after `App.valid_ident`** (`[A-Za-z_][A-Za-z0-9_]*`),
  and model field lists are fixed at `App.model(...)` time. Values remain
  bound parameters.
- `model_query(m, tail, params)` appends a caller-supplied SQL tail
  verbatim by design (it is the escape hatch for joins/aggregates). Treat
  `tail` as code; never build it from user input.
- `por db query` / `por db exec` take SQL from the command line as
  intended for a developer CLI; they do not accept user input from the
  network.

## HTTP server

(`ext/web_ext.c`, `lib/Web.pooria`)

- Request line ≤ 8 KiB, headers ≤ 32 KiB, body ≤ 1 MiB default
  (configurable via `web_server_config`), 256 connections, header timeout
  10 s, idle timeout 30 s.
- Header parsing is bounded; the parser was audited for the boundary
  case where the last header precedes the terminating blank line (fixed:
  the search range now includes the final CR).
- Percent-decoding of the request path is bounded; a decode failure is a
  400.
- `Web.cookie` performs a safe lookup; direct indexing of a cookies map
  raises a catchable error (not a crash).
- Response bodies/headers are written through `build_response`, which
  escapes nothing in body bytes (correct for HTTP) and rejects header
  names/values containing CR/LF (header injection guard — see
  `ext/web_ext.c build_response`).
- The server is single-threaded; a slow handler blocks other connections.
  There is no built-in connection quota per IP or request-body streaming.

## Static server (`por serve`)

- Serves `GET`/`HEAD` only.
- Rejects any path with a `..` segment, a backslash or a control byte
  after percent-decoding (`403`); strips leading `/`; containment is
  checked on the normalised relative path before joining with the root.
- Sends `X-Content-Type-Options: nosniff` and `Cache-Control: no-cache`.
- One connection is handled at a time; intended for development, not
  production hosting.

## Session and token security (framework)

- Session ids are 32 random bytes from the CSPRNG, base64url-encoded.
- The session cookie carries `sid.expiry_ms.hmac_sha256(secret, sid +
  "." + expiry_ms)`; verification is constant-time and checks expiry. A
  tampered or expired cookie yields no session (`""`).
- Cookie attributes: `Path=/; HttpOnly; SameSite=Lax` plus `Secure` when
  the store sets it (`store.secure`; default `false` for local dev).
- Bearer tokens: `base64url(json{sub,exp}) + "." + hmac_sha256(secret,
  p64)`; constant-time verification and expiry check. Tokens are
  stateless (no revocation list).
- The default `Config.secret` is random per process; production apps must
  set `APP_SECRET` or `cfg.secret`, otherwise sessions and tokens do not
  survive a restart.
- Session data is server-side (in-memory); the cookie is an opaque id.

## File system extension

- `fs_remove_all` walks with `lstat` and never follows symlinks.
- `fs_copy`/`fs_move` stream in 64 KiB chunks with size limits; failures
  raise `io` with the OS message.
- All path arguments are validated as `Text`; metadata is returned as
  Maps (no raw pointers cross into POORIA).

## Child processes

- `System.exec`/`spawn` use `fork` + `execvp` with an argv list; **no
  shell** is involved, so arguments are passed verbatim.
- `exec` captures stdout/stderr with a timeout (default 30 s) and kills
  the child with SIGKILL on timeout.
- `System.shell` is an explicit convenience wrapping `/bin/sh -c`; treat
  its argument as code.
- `por_runtime_init` installs a shutdown hook that reaps the async
  scheduler; child processes outliving the parent are not tracked.

## Native bridge invariants

(`ext/pooria.h`, `ext/runtime.c`)

- Every native validates argument count and types through
  `por_check_arg` / `POR_ARG_*` macros; a mismatch throws a catchable
  `fault` before any pointer is touched.
- Values that must survive GC across allocations are rooted with
  `por_root`/`por_unroot` or registered as root providers
  (`por_roots_add`); C-side tables holding POORIA values (task queues,
  timers, server connections) register providers.
- Handles are per-slot integers validated against the slot table; a
  stale/foreign handle throws `fault`.
- Errors are raised with `por_throw_msg(vm, kind, ...)`; natives return
  immediately after raising.
- Map construction in extensions sequences key/value pops explicitly
  (the VM's argument evaluation order is unspecified).

## Verification performed

- `make test-asan` builds the entire toolchain with
  `-fsanitize=address,undefined` and leak detection, and runs the unit,
  package, integration, package-manager, examples and ecosystem suites
  plus the 7-target fuzz smoke. Any leak or UB report fails the run.
- `tests/stdlib.sh` exercises the crypto, database, network, web, UI,
  system, async and framework paths through the real binary.
- Fuzz smoke covers lexer, parser, sema, `.pbc`, JSON, zip and manifest
  targets (3000 iterations each, deterministic seed).
- The ASan build caught and we fixed a null read in the web client
  (`headers_get(NULL, ...)` placeholder line), a use-after-free in
  `Database.migrate`'s duplicate-version error path, and a header-boundary
  parsing bug in the HTTP server (dropped last header).
- The native `por test` suites caught three more extension defects, all
  fixed: `Async.first_done` busy-spun in the main state (no progress on
  sleeping tasks), `Async.step` returned Bool while typed Int, and
  `Crypto.random_int` called a native registered with the wrong arity.
  `Async.after` also returned 0 for every timer id (now unique), and a
  task failure no longer prints a spurious "uncaught error" trace when its
  error is awaited and handled.

## Residual risks / known limitations

- Sessions and rate-limit buckets are per-process memory.
- No CSRF token generator is built in (SameSite=Lax default, or custom
  middleware).
- No request-body streaming for large uploads (bounded in memory).
- HTTP server has no TLS listener of its own in `Web.pooria`; use `Network`
  TLS directly or a reverse proxy.
- Mbed TLS `MBEDTLS_SSL_PROTO_TLS1_2` is the floor; SSLv3/TLS1.0/1.1 are
  not enabled in the config.
- `Web` client follows redirects only via `Web.follow` (explicit hop
  limit); `Web.get` never follows automatically.
- `Network.tls_*` sign/verify paths and certificate verification against
  a real CA were tested only with the system bundle when available; CI
  runs offline.
