# POORIA

**POORIA** is a general-purpose, statically-typed programming language with its
own compiler and execution engine — implemented from scratch in C11, with no
foreign compiler frameworks, parser generators, or embedded runtimes.

```pooria
# FizzBuzz, in POORIA
for i from 1 to 100 do
  if i % 15 == 0 then
    print("FizzBuzz").
  else if i % 3 == 0 then
    print("Fizz").
  else if i % 5 == 0 then
    print("Buzz").
  else
    print(to_text(i)).
  end
end
```

Statements end with `.`, blocks open with an intro word (`then` / `do`) and
close with `end`, there is no `=` operator (`let x be 1.` / `set x to 2.`), and
the prelude exposes exactly eight names: `print input len type_of to_text
to_int to_num assert` (see `spec/POORIA.md` §7.1).

## Quick start

```sh
make                    # builds ./por with gcc (vendored SQLite + Mbed TLS)
./por run examples/fizzbuzz.pooria
./por repl              # interactive REPL (declarations persist)
```

```sh
por run   <file.pooria>    # compile and execute
por run   <file.pbc>    # execute verified bytecode
por build <file.pooria>    # compile to a .pbc file (verifies on load)
por check <file.pooria>    # parse + analyze + verify, don't run
por test  [paths...]    # run *_test.pooria or *_test.por programs (see --help)
por fmt   [--check] <p> # format source in place; comments preserved
por dis   <file>        # disassemble .pooria, legacy .por, or .pbc
por repl                 # REPL
por version
```

Source commands accept legacy `.por` files for compatibility; new files,
projects, and examples use `.pooria`.

```sh
por init my-app         # new project (pooria.json, src/main.pooria, lock)
por install hello       # add a dependency (SHA-256 verified, lockfile updated)
por add hello           # alias of install with manifest update
por list / por verify   # what's installed / re-check every file's checksum
por search <query>      # registry search
por publish [--upload]  # pack dist/<name>-<ver>.ppkg (+ upload via gh)
por validate <path>     # validate manifests, lockfiles, registry docs, .ppkg
```

SDK commands:

```sh
por dev [entry] [--watch]  # run the project entry; rebuild on change
por serve [dir] --port N   # static HTTP/1.1 server (safe path handling)
por docs [paths] [-o DIR]  # extract # doc comments to Markdown/JSON
por doctor                 # check toolchain + extension capabilities
por db create|status|tables|query|exec|migrate ...   # SQLite CLI
por lint [paths]           # style checks (trailing space, tabs, long lines)
por clean [--dist]         # remove build artifacts
```

## Ecosystem standard library

On top of the core modules (`Math Strings Collections IO Files Time`), the
binary ships these POORIA modules (`lib/*.pooria`, embedded at build time):

```pooria
use Crypto.     # SHA-256/512, HMAC, PBKDF2, AES-GCM, ChaCha20, tokens  (Mbed TLS)
use JSON.       # strict JSON codec + URL/form encoding
use Database.   # SQLite: exec/query, prepared statements, transactions, migrations
use PooriaDB.   # standalone PooriaDB engine (experimental; docs/POORIADB.md)
use Network.    # TCP/UDP/DNS/TLS sockets with timeouts
use Web.        # HTTP/1.1 client + poll(2) server, router, middleware, cookies
use System.     # env, args, host info, child processes (no shell)
use Async.      # cooperative tasks, await, channels, timers, cancellation
use UI.         # widget tree + terminal renderer (box drawing, modals, focus)
use App.        # application framework on top of Web/Database/Crypto
```

Example — an HTTP JSON API in ~20 lines:

```pooria
use App.
use Web.

let app be App.create_default("demo").
App.app_use(app, App.json_errors()).
App.get(app, "/hello/:name", function(ctx as Map[Any, Any]) as Any
  return {"message": "hello " + App.ctx_param(ctx, "name")}.
end).
App.run_app(app).
```

Example — SQL with bound parameters and a transaction:

```pooria
use Database.
let db be Database.open("app.db").
Database.exec_simple(db, "CREATE TABLE notes(id INTEGER PRIMARY KEY, body TEXT)").
let r be Database.exec(db, "INSERT INTO notes(body) VALUES (?)", ["hello"]).
print(r.last_id).
print(Database.query(db, "SELECT * FROM notes WHERE id = ?", [r.last_id])).
```

Reference: **[docs/STDLIB.md](docs/STDLIB.md)** (all modules),
**[docs/FRAMEWORK.md](docs/FRAMEWORK.md)** (`App` guide and limitations),
**[docs/SDK.md](docs/SDK.md)** (`por` commands).

## What's in the box

| Component | Status |
|---|---|
| Spec (`spec/POORIA.md`) | ✅ normative v0.1 with full grammar |
| Source reader, lexer, tokens | ✅ |
| Recursive-descent parser → AST | ✅ |
| Symbol table, scope resolver, type checker | ✅ static types, records, closures |
| IR + custom bytecode ISA | ✅ ~60 opcodes, stack machine |
| Bytecode verifier | ✅ structure, control-flow, stack dataflow |
| `.pbc` file format | ✅ CRC32-protected, verified on load |
| Custom VM | ✅ frames, cells/upvalues, try/unwind, overflow guards |
| Runtime values + GC | ✅ tagged values, mark-sweep collector |
| Standard library | ✅ Core/Math/Strings/Collections/IO/Files/Time + Crypto/JSON/Database/PooriaDB/Network/Web/System/Async/UI/App (`lib/*.pooria`, embedded) — docs/STDLIB.md |
| Native extension layer | ✅ `ext/*.c`: filesystem, async scheduler, crypto (Mbed TLS 3.6.2), SQLite 3.55.0, PooriaDB 0.1.0 (standalone engine, vendored), TCP/UDP/DNS/TLS, HTTP client/server, terminal UI, processes (`ext/pooria.h` bridge) |
| SDK commands | ✅ `por dev/serve/docs/doctor/db/lint/clean` (+ `add` alias) — docs/SDK.md |
| CLI (`por`) + REPL | ✅ |
| Package manager | ✅ `init/install/remove/update/list/search/info/verify/publish/validate`, lockfile, SHA-256 integrity, offline cache, local+remote registries |
| POORIA Language API | ✅ REST service for language work — POORIA client → HTTP → SQLite, plus `por check`/`por run`/`por docs`/`por fmt` jobs and semantic analysis (`api/`) — docs/API-SERVICE.md |
| Automated tests | ✅ 496 language unit + 195 package unit checks; 52 integration + 69 package-manager E2E + 12 examples + 36 ecosystem + 129 API checks + 5 native `por test` suites + PooriaDB guards; 8-target fuzz smoke |
| Platforms | ✅ Linux (Ubuntu) + Windows (MSYS2 UCRT64/MinGW-w64) — both green in CI on every push; macOS expected (POSIX paths) but untested; MSVC not supported |
| VS Code extension | ✅ syntax grammar, diagnostics, completion, hover, go-to-definition/references, snippets — 89 tests, own CI job |
| Standalone LSP (`por lsp`), debugger | ❌ not yet (see ROADMAP.md) |
| Self-hosting | ❌ not yet (staged plan in ROADMAP.md — never claimed before demonstrated) |

**Repository boundary:** this is the ecosystem distribution, so the API
service ships with the compiler/runtime, standard library, package manager,
and editor tooling it uses. It is not a thin wrapper around
`pooria-language`; the API documentation explains the overlap and the
recommended long-term separation without removing required components.

## Examples

- `examples/fizzbuzz.pooria` — control flow
- `examples/wordcount.pooria` — strings, maps, sorting
- `examples/stats.pooria` — functions, lists, `Int → Num` widening
- `api/demo.pooria` — scripted tour of the POORIA Language API (docs/API-SERVICE.md)

```sh
./por run examples/wordcount.pooria
```

## Testing

```sh
make test               # tests/unit.c + tests/pkg.c + integration + package
make test-asan          # everything again under ASan/UBSan with leak detection
make bench              # reproducible micro-benchmarks (bench/README.md)
```

The integration suite drives the real `por` binary over golden programs:
language features, standard library, error traces, `.pbc` round-trips
(including corruption rejection), multi-module imports with cycle detection,
REPL sessions, exit codes, and a GC stress test. `tests/package.sh` runs the
full package-manager lifecycle against a **local mock registry** built from
`por publish` output — no network and no GitHub token — covering install,
transitive dependencies, verification, tamper detection, offline mode,
conflicts and validation.

## Project layout

```
spec/POORIA.md    normative language specification (grammar in §3, §8)
src/              compiler + runtime (C11; core needs only libc/libm)
ext/              native extension layer (C11): pooria.h bridge + ext_*.c
vendor/sqlite/    embedded SQLite 3.55.0 amalgamation (Public Domain)
vendor/mbedtls/   Mbed TLS 3.6.2 (Apache-2.0) + ext/mbedtls_cfg/
vendor/pooriadb/   PooriaDB 0.1.0 engine snapshot (see vendor/pooriadb/README.md)
  source lexer parser sema        front end
  ir lower codegen bc verify      middle end (bytecode)
  format                           .pbc writer/reader
  value gc vm natives             execution engine
  compile cli repl disasm         driver, CLI, REPL
  fs sha256 json semver           package-manager foundations
  manifest lockfile zip           manifest, lockfile, .ppkg archives
  http registry resolver          fetching, metadata, dependency resolution
  pkgman publish cmd_pkg          commands: init/install/…/publish/validate
lib/*.pooria         standard library, embedded at build time via tools/embed.py
tests/            unit + integration suites
examples/         runnable example programs
docs/             architecture notes, roadmap
```

## Documentation

- **[spec/POORIA.md](spec/POORIA.md)** — the language: grammar, types,
  semantics, stdlib surface, bytecode overview.
- **[docs/architecture.md](docs/architecture.md)** — how the compiler and VM
  are put together.
- **[docs/package-manager.md](docs/package-manager.md)** — commands, layout,
  ranges, resolution, offline mode, module integration, platform support.
- **[docs/package-format.md](docs/package-format.md)** — the `.ppkg` archive
  format and its safe-extraction rules.
- **[docs/registry.md](docs/registry.md)** — registry document schemas and
  how to run one (including a local mock).
- **[docs/package-security.md](docs/package-security.md)** — threat model,
  guarantees, and the honest list of residual risks.
- **[bench/README.md](bench/README.md)** — micro-benchmark harness: measure
  before optimizing; machine-dependent numbers, no cross-language claims.
- **[docs/STDLIB.md](docs/STDLIB.md)** — ecosystem standard library API
  reference (Crypto, JSON, Database, PooriaDB, Network, Web, System, Async, UI, App).
- **[docs/FRAMEWORK.md](docs/FRAMEWORK.md)** — the application framework:
  lifecycle, controllers, middleware, validation, auth, sessions, ORM,
  migrations, limitations.
- **[docs/SDK.md](docs/SDK.md)** — SDK command reference.
- **[docs/CONTRIBUTING.md](docs/CONTRIBUTING.md)** — build, test, style and
  the ground rules for changes (no fake features, no weakened tests).
- **[ROADMAP.md](ROADMAP.md)** — staged plan toward self-hosting and the tool
  ecosystem (only shipped things are claimed).

## Design highlights

- **Static types with a dynamic escape hatch**: `Any` for FFI-ish code; every
  value is still tagged at runtime.
- **Exactly one implicit conversion**: `Int → Num`, applied by the compiler at
  every widening site (an explicit `tonum` opcode) so runtime tags match
  static types.
- **Verified bytecode**: every `.pbc` is decoded within bounds and
  stack-verified before it can execute; loads re-verify after CRC checks.
- **REPL-safe image growth**: protos/records/modules are referenced by index,
  so live objects survive image reallocation between snippets.
- **Honest self-hosting roadmap**: Stage 1 is this C compiler; self-hosting is
  only claimed once POORIA compiles its own source (see ROADMAP.md).
