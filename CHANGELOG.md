# Changelog

All notable changes to POORIA. Versions follow the compiler version in
`src/common.h` (`POR_VERSION`).

## Unreleased — PooriaDB engine module (2026-12-15)

Official support for the standalone PooriaDB engine, added alongside
the SQLite `Database` module (which is unchanged) — docs/POORIADB.md:

- vendored engine (`vendor/pooriadb/`, pinned `xpoorib/pooria-db@d0640e6`,
  built offline into `build/libpooriadb.a`; POSIX-only, `POR_POORIADB`
  opt-out, off by default on Windows) with one marked local fix
  (`schema.c`: restore primary-key state on catalog load — without it a
  reopen/rollback silently accepted duplicate keys).
- native addon `ext/pooriadb_ext.c` (handle slot 22, shutdown closer,
  `db`/`fault` error kinds, rooted row conversion) registered as
  `por_ext_pooriadb_register(POR_EXT_ABI)`; `lib/PooriaDB.pooria` exposes
  `open/close/execute/query` (+ `begin/commit/rollback`, `version`)
  with positional `?` parameters.
- tests `tests/pooriadb_test.pooria` (create/insert/read, injection as
  data, multi-statement, commit/rollback/abort, bulk rows, BUSY,
  reopen + primary-key regression, stale handles; auto GC-stress pass)
  and guards `tests/pooriadb.sh` (no sqlite in the engine, doctor,
  suite); CI: guard step, `pooriadb-opt-out` job, 16-module VS Code
  catalog sync.
- honest limitations documented: experimental, statements not reusable
  (re-parsed per call), not API-compatible with `Database`, SQL subset
  quirks (strict column types, no `AS`, aggregate column name `""`).

## Unreleased — POORIA Language API (2026-12-15)

A REST API dedicated to the language, in `api/` (docs/API-SERVICE.md):
POORIA client (`client.pooria`) → HTTP → SQLite, plus `por check` /
`por run` / `por docs` jobs executed by the server.

- `api/server.pooria` — App-framework service: health/version/modules,
  program CRUD, run with per-job timeout + history, `POST /api/check`;
  `{ok,data}` / `{ok,error}` envelopes (`api/envelope.pooria`), migrations,
  validation, cascade delete.
- `api/client.pooria` — the language → API connection (Web client).
- `api/demo.pooria` — scripted tour with a golden transcript.
- `tests/api.sh` — 41 checks (protocol over real sockets, restart
  persistence, 501 disabled-exec path); wired into `make test` and
  `make test-asan`.

## Unreleased — Audit & repair pass (2026-12-15, after the ecosystem expansion)

Independent audit of compiler, runtime/GC, package manager, CLI, docs,
VS Code extension and test infrastructure, with fixes applied directly.
Register: `docs/REPAIR-2026-12-15.md`.

### Fixes

- **GC rooting** (`ext/db_ext.c` `row_to_map`): values are rooted across
  allocations; under `POR_GC_STRESS=1` Database rows previously returned
  the column name in place of the value. All 15 unsequenced
  `map_set(vm, K, vm_pop(vm))` sites in `ext/net_ext.c`/`ext/ui_ext.c`
  converted to rooted helpers. `tests/stdlib.sh` runs the native suites
  under `POR_GC_STRESS=1` (36 checks).
- **ZIP extraction** (`src/zip.c`): overflow-safe `cd_off`/`cd_size`
  check, case-insensitive duplicate rejection, DOS directory attribute
  handling, rejection of directory entries carrying data, rollback of
  files written when extraction fails partway.
- **Filesystem** (`src/fs.c`): atomic `fs_write_file` (temp + rename);
  `fs_mkdir_p` errors when a path component is a regular file; new
  `fs_is_dir_nofollow` used by `por test`/`por fmt`/`por docs` so symlink
  loops no longer recurse (`integration` 49 → 50).
- **Package manager** (`src/pkgman.c`): check `fs_mkdir_p` results.
- **VM** (`src/vm.*`, `ext/runtime.c`): temporary-root stack 8 → 64 and
  hard error instead of silent drop / overflow.
- **Build**: warnings visible only under `-O1`/ASan/UBSan cleared (null
  format strings, `sprintf` → `snprintf`, truncation check in tests).
- **VS Code**: regenerated `stdlib.json` + bundled `lib/*.pooria` for all 15
  modules (ecosystem modules were missing); `assert` added to the
  prelude (8 names, spec §7.1) and the prelude grammar rule.

### Tests

- `tests/pkg.c`: 149 → 172 hostile-archive battery, → 190 with fs-helper
  and extra hostile ZIP cases, → 195 with the hyphenated-package import
  mapping tests.
- `tests/integration.sh`: 49 → 50 (symlink-loop discovery).
- `tests/stdlib.sh`: 35 → 36 (native suite under GC stress).
- `fuzz/`: new sandboxed `zipextract` target (8 targets total);
  `make fuzz-smoke` runs it.
- Full ASan/UBSan + leak run after the changes: 0 findings over all
  suites and the 8-target fuzz smoke.

### Documentation

- New `SECURITY.md` (private vulnerability reporting, no invented
  contact), `LICENSING.md` (repository has no root license yet — owner
  decision; third-party licenses listed), `docs/GETTING-STARTED.md`
  (every code block executed), `docs/REPAIR-2026-12-15.md` (register).
- README prelude count fixed (seven → eight); test counts synced;
  historical reports (`ENGINEERING_AUDIT`, `FINAL_ROADMAP`,
  `FINAL_ENGINEERING_AUDIT`, `FINAL_PROJECT_REPORT`) labelled as dated
  records.

## Unreleased — Ecosystem expansion (compiler 0.1.0)

A large, additive expansion around the existing C11 compiler/VM. The
language, its grammar and all existing tests are unchanged; every new
capability lives in `ext/` (native extensions), `lib/` (POORIA stdlib
modules) or `src/sdk.c` (SDK commands).

### Native extension layer (`ext/`)

- **Native API bridge** (`ext/pooria.h`, `ext/runtime.c`): typed argument
  validation macros, GC rooting (`por_root`/`por_unroot`, root providers
  `por_roots_add`), resource handles with closers
  (`por_handle_new`/`por_handle_set_closer`), structured error throwing
  (`por_throw_msg`), re-entrant C→POORIA calls, and a virtual-machine
  suspension hook for the async scheduler.
- **Runtime natives**: `json_encode`, `json_encode_pretty`, `json_decode`,
  `url_encode`, `url_decode`, `error_make`, `error_kind`,
  `error_message`.
- **Filesystem** (`ext/fs_ext.c`): `fs_stat`, `fs_size`, `fs_mtime_ms`,
  `fs_mkdir_all`, `fs_copy`, `fs_move`, `fs_remove_all` (symlink-safe
  walk), `fs_list_info`, `path_join/dirname/basename/extension/stem/
  is_abs/abs/normalize`, `fs_temp_dir`, `fs_home_dir`.
- **Async** (`ext/async_ext.c`): cooperative task scheduler — tasks,
  `await`, timers (`after`), bounded channels, cancellation, stats.
- **Crypto** (`ext/crypto_ext.c`, Mbed TLS 3.6.2): SHA-1/256/512,
  HMAC-SHA256/512, PBKDF2, AES-256-GCM, ChaCha20-Poly1305, CSPRNG,
  constant-time compare, base64/hex, ECDSA/RSA sign/verify.
- **Database** (`ext/db_backend.h`, `ext/db_sqlite.c`, `ext/db_ext.c`):
  backend vtable + embedded SQLite 3.55.0 implementation; prepared
  statements, transactions, migrations, introspection.
- **Network** (`ext/net_ext.c`): TCP/UDP/DNS and TLS (Mbed TLS) with
  timeouts; TLS verification on by default.
- **Web** (`ext/web_ext.c`): HTTP/1.1 client (http/https, chunked,
  redirect support in library code) and a `poll(2)`-based server engine
  with keep-alive, limits and timeouts.
- **Static server** (`ext/web_server.c`): dependency-free static file
  server used by `por serve`.
- **UI** (`ext/ui_ext.c`): widget tree (box, text, button, input, spacer,
  progress, modals), focus/edit state, terminal grid renderer with box
  drawing and optional ANSI.
- **System** (`ext/sys_ext.c`): args, environment, platform/arch, hostname,
  CPU count, process exec/spawn/wait with timeouts (fork+execvp, no shell).
- **Build**: `Makefile` gains `EXT_SRC`, vendored backends (`POR_SQLITE`,
  `POR_TLS`), `-Iext`, `-lpthread -lm`, ASan/UBSan flags including the
  extension defines, and `tests/stdlib.sh` in `test`/`test-asan`.
  Vendored: SQLite 3.55.0 (`vendor/sqlite`, Public Domain) and Mbed TLS
  3.6.2 (`vendor/mbedtls`, Apache-2.0) with `ext/mbedtls_cfg/`.

### Standard library (`lib/*.pooria`, embedded)

New modules (all written in POORIA and compile-checked with `por check`):

- `Crypto.pooria` — hashing, HMAC, password hashing, AEAD seal/open, tokens,
  base64/hex, signatures.
- `JSON.pooria` — encode/decode, `decode_or`, `is_valid`, URL/form codecs.
- `Database.pooria` — connections, exec/query, prepared statements,
  transactions, migrations, introspection.
- `Network.pooria` — TCP/UDP/DNS/TLS wrappers with typed result records.
- `Web.pooria` — client helpers, router with `:param` and `*` splat,
  middleware chain, CORS/security/bearer middleware, cookie helpers
  (`cookie(req, name, default)`), response builders, server loop helpers.
- `System.pooria` — env, args, host info, child processes.
- `Async.pooria` — spawn/await/channels/timers/all/first_done/stats.
- `UI.pooria` — widget constructors, value get/set, focus, modals,
  snapshot/render_to, event pumping and input editing.
- `App.pooria` — **application framework**: config, app lifecycle, controllers
  and contexts, middleware (json errors, security headers, request id,
  logging, rate limiting, sessions, bearer auth), validation rules,
  sessions with HMAC-signed cookies, password/token auth, ORM model
  helpers with identifier validation, migrations, error→status mapping.

### SDK CLI (`src/sdk.c`, `src/sdk.h`, wired in `src/cli.c`)

- `por dev [entry] [--watch] [-- args...]` — run the project entry; rebuild
  on change with `--watch`.
- `por serve [dir] [--port N] [--host ADDR]` — static HTTP/1.1 server.
- `por docs [paths...] [-o DIR] [--json]` — doc-comment extraction.
- `por doctor` — toolchain + extension capability check.
- `por db create|status|tables|query|exec|migrate` — SQLite CLI.
- `por lint [paths...]` — style checks.
- `por clean [--dist]` — remove build artifacts.
- `por add` — alias of `por install` (manifest update + sync).
- `por doc` — alias of `por docs`.
- `por pkg`, `por dbg`, `por lsp` remain explicitly unavailable (exit 2).

### Fixes discovered while building the ecosystem

- `src/sema.c`: closures capturing a local reassigned after capture
  (upvalue cell stamping) — bindings now track references collected at
  scope pop so captured variables become cells reliably.
- `ext/web_ext.c`: the request parser dropped the **last header** before
  the terminating blank line (the CR search range excluded the final
  CR), so a `Content-Length` sent last lost the body; fixed range.
  Also: POST body ordering fixes in map construction (argument
  evaluation order), handler errors now pass through middleware
  post-processing (`Web.run_chain` catches at the chain end).
- `ext/db_ext.c`: use-after-free in `Database.migrate` duplicate-version
  error path (`items[i].version` read after `free(items)`).
- `lib/Web.pooria`: `as_response` now emits JSON for `List` handler results
  (previously `to_text`).
- `lib/Database.pooria`, `lib/Network.pooria`: fixed to pass `por check`
  (typed indexing casts, `db_exec` 3-arg calls, `set ... to ...`).
- `src/pkgman.c`: `por init` template now uses `#` comments (valid POORIA).
- `lib/Crypto.pooria`, `lib/Web.pooria`, `lib/App.pooria`: line-length/whitespace
  cleanup so `por lint` passes on `lib/` and `src/`.
- `lib/Async.pooria`: `first_done` spun forever when called from the main
  state (it relied on `yield_now`, which is a no-op outside a task, so
  sleeping tasks never progressed); it now pumps the scheduler with
  `step()` and returns -1 when all remaining tasks are deadlocked.
- `ext/async_ext.c`: `Async.step()` returned a Bool although declared
  `as Int` (now returns 1/0); `Async.after` returned 0 for every timer
  (now an incrementing timer id); a failing task printed a spurious
  "uncaught error" trace to stderr even though its error is captured and
  re-raised on `await` (task slices now run with tracing suppressed).
- `ext/crypto_ext.c`: `crypto_random_int` was registered with arity 3
  while `Crypto.random_int` declares and calls it with 2 arguments, so
  every call raised an arity fault. Arity is now 2.

### Tests

- `tests/stdlib.sh` (36 checks): Async, Crypto, JSON, Database, Network
  loopback (two processes), Web server+client loopback (two processes),
  UI, System, App framework end-to-end, `por doctor`, `por docs`,
  `por lint`, `por db` CLI, `por serve`, `por init`+`por dev`, and the
  `por test tests` run of the POORIA-level suites below.
- Native POORIA test suites (`por test tests`): `tests/crypto_test.pooria`,
  `tests/database_test.pooria` (incl. rollback, constraint errors,
  migrations), `tests/framework_test.pooria` (validation rules, tokens,
  signed session cookies, middleware end-to-end via `App.app_handle`,
  ORM model helpers, identifier validation), `tests/system_async_test.pooria`
  (System exec/env, Async channels/timers/cancellation/first_done,
  JSON/Web routing/matching/cookies).
- Existing suites: unit 496, pkg 149, integration 49, package 69,
  examples 12 (`examples/framework_api.pooria` added), fuzz-smoke 7
  targets — all green before and after.
- `make test-asan` covers the new extension code under ASan/UBSan with
  leak detection.

### Documentation

- `docs/STDLIB.md` — API reference for the new modules and build options.
- `docs/FRAMEWORK.md` — application framework guide and limitations.
- `docs/SDK.md` — SDK command reference.
- README/ROADMAP updated to reflect the new components and honest status.
