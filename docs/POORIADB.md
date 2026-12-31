# PooriaDB — the standalone engine module (experimental)

`PooriaDB` is the ecosystem's **second storage module**, next to (and
*not* replacing) the SQLite-backed [`Database`](STDLIB.md#3-database)
module. It exposes the standalone **PooriaDB** engine
(<https://github.com/xpoorib/pooria-db>) — its own B+tree, page store,
WAL, transactions and SQL executor — as POORIA natives. Storage has **no
SQLite dependency**: the engine never touches `sqlite3`, and
`tests/pooriadb.sh` fails the build if a `sqlite` reference appears in
the vendored sources.

> **Status: experimental.** The API may change, the engine is young
> (0.1.0), and the limitations section below is required reading before
> you store anything you care about.

## Dependency acquisition and versions

There is nothing to download at build time: the engine is **vendored**
in `vendor/pooriadb/` as a source snapshot, like `vendor/mbedtls` and
`vendor/sqlite`, so a clean checkout builds offline.

| | |
|---|---|
| upstream | `xpoorib/pooria-db`, engine directory only (`src/database/*`) |
| pinned commit | `d0640e66e06a90c3f00e75f7cc6b3b77adc702b7` |
| upstream version | `0.1.0` (format version 1) — reported at runtime by `PooriaDB.version()` |
| local change | one marked fix in `vendor/pooriadb/schema.c` — see [Local engine fix](#local-engine-fix) |
| refresh procedure | documented in `vendor/pooriadb/README.md` |

## Building

A clean checkout needs no network and no extra tools beyond what the
ecosystem already requires:

```sh
git clone https://github.com/xpoorib/pooria-ecosystem
cd pooria-ecosystem
make -j            # builds build/libpooriadb.a and links it into ./por
make test          # includes tests/pooriadb_test.pooria (also under POR_GC_STRESS=1)
bash tests/pooriadb.sh   # guards: SQLite independence, doctor, suite
```

Build options:

| variable | default | effect |
|---|---|---|
| `POR_POORIADB=1` | yes on Linux/macOS | compile `vendor/pooriadb/*.c` into `build/libpooriadb.a`, build `ext/pooriadb_ext.c`, register the natives, embed `lib/PooriaDB.pooria` |
| `POR_POORIADB=0` | — | opt out; `PooriaDB` still compiles but its natives are absent — every call raises `fault`, and `tests/pooriadb_test.pooria` skips itself |
| Windows (MSYS2/MinGW) | **off by default** | the engine is POSIX-only (`flock`, `pread`/`pwrite`, pthreads); force with `POR_POORIADB=1` only on a toolchain that provides them |

`make distclean` removes the engine objects with the rest of `build/`.
Because the Makefile does not encode flag changes, switching
`POR_POORIADB` requires `make clean` (or `make distclean`) first — this
is exactly what the CI opt-out job does.

## API

```pooria
use PooriaDB.

let db be PooriaDB.open("/tmp/app.pdb").          # create/open a file
PooriaDB.execute(db, "CREATE TABLE t (id INTEGER PRIMARY KEY, v TEXT)", []).
PooriaDB.execute(db, "INSERT INTO t (id, v) VALUES (?, ?)", [1, "hello"]).
let rows be PooriaDB.query(db, "SELECT id, v FROM t WHERE id = ?", [1]).
PooriaDB.close(db).
```

| function | returns | notes |
|---|---|---|
| `open(path)` | `Int` handle | plain file path (no DSN forms, no `:memory:`); creates if missing; raises `db` on failure — including `PDB_ERR_BUSY` when the file is already open in this process |
| `close(handle)` | – | flush + WAL checkpoint + release lock; raises `fault` on a stale/double close |
| `execute(handle, sql, params)` | `{"ok": true}` | one or more statements, **no row results**; same `params` bound to each statement; raises `db`/`fault` |
| `execute_simple(handle, sql)` | as `execute` | without parameters |
| `query(handle, sql, params)` | `List[Map]` | **exactly one statement**; rows keyed by column name; `INSERT/UPDATE/DELETE` via `query` return one row `{"kind": n}` (0=SELECT, 1=INSERT, 2=UPDATE, 3=DELETE, 4=TX) |
| `query_simple(handle, sql)` | as `query` | without parameters |
| `begin/commit/rollback(handle)` | – | explicit transactions via SQL; helpers around `execute` |
| `version()` | `Text` | engine version (`"0.1.0"`); also a cheap probe that this build includes the extension |

**Parameters.** `params` is a `List[Any]` bound positionally to `?`
placeholders. `nil`, `Bool`, `Int`, `Num` and `Text` bind; records,
lists and maps raise `fault` (they are rejected, never stringified).
Missing/extra parameters raise `db`. Binding is a copy — the engine
takes ownership of its own value buffers and the addon frees them after
each call.

**Errors.** Two catchable kinds: `db` for engine failures (SQL errors,
constraint violations, busy files — `e.message` carries the engine's
text) and `fault` for the addon's own contract violations (stale
handles, bad argument types).

## Handle lifetime, shutdown, GC and concurrency

- **Handles** are 1-based ids in handle slot `SLOT_PDB` (22), mapping to
  the engine's `pdb_db*`. A closed handle is tombstoned: any later use
  raises `fault` — a stale id is never dereferenced.
- **Shutdown cleanup.** The slot closer calls `pdb_close` on every
  surviving handle when the VM tears down (normal exit *and* error
  exit), so a program that forgets `close()` still checkpoints the WAL
  and releases the file lock before the process ends.
- **GC.** The addon never hands raw engine memory to POORIA: query rows
  are converted into rooted POORIA values with the push/pop parking
  pattern (the same one the audit used to fix the `Database` row
  bug), and the engine's `pdb_result` is freed before returning. The
  suite runs under `POR_GC_STRESS=1` (collector before every
  allocation) in `tests/stdlib.sh`.
- **Concurrency.** The VM is single-threaded and each native runs to
  completion, so one handle is only ever used by one call at a time.
  The engine itself is **not thread-safe**, and each open handle holds
  an exclusive non-blocking `flock` on the file: opening the same file
  twice in one process (even read-only) fails with `db` (`BUSY`).
  One writer per file, globally — see upstream `docs/usage.md` for the
  WAL/locking protocol.

## SQL dialect quirks (engine subset)

The engine implements a SQL *subset* (upstream `docs/usage.md`). The
differences you will hit coming from SQLite:

- **Strict column types** — no SQLite affinity: a `TEXT` column rejects
  `NULL` and non-text values. Declare `NIL`-typed columns for nullable
  data, `INT`/`NUM`/`TEXT`/`BOOL` for typed data. Column types are
  mandatory.
- **No `AS` keyword** — column aliases are bare identifiers
  (`SELECT id x FROM t`); `SELECT id AS x` is a syntax error.
- **Aggregate result names** — `SELECT COUNT(*) …` returns its value
  under the **empty-string** column name (`row[""]`); prefer counting
  rows in POORIA (`len(query(...))`).
- `query` accepts exactly one statement; `execute` accepts multiple.
- Not implemented: subqueries, `LEFT`-hand things beyond basic joins,
  views, triggers, `ALTER`, `LIKE`, `IN`, `CASE` — check upstream
  `docs/usage.md` for the authoritative list.

## Local engine fix

`vendor/pooriadb/schema.c` carries one clearly marked local change that
is **not yet upstream** at the pinned commit: catalog deserialization
recomputes `pk_count`/`pk_alias`. Without it, *any* catalog reload —
opening an existing file, `ROLLBACK`, or a statement-abort — silently
dropped the `INTEGER PRIMARY KEY` rowid alias, and **duplicate primary
keys were accepted** (reproduced in pure C against the unmodified
engine; see `vendor/pooriadb/README.md`). `tests/pooriadb_test.pooria`
pins the fixed behavior with a duplicate-after-reopen regression test.
Push the fix to `xpoorib/pooria-db` and drop the local change when the
pin includes it.

## Honest limitations

1. **Experimental.** Not production-hardened; error messages, result
   shapes and this module's function set may change.
2. **Prepared statements are not reusable.** There is no
   `prepare`/`step`/`reset` surface: every `execute`/`query` call
   re-parses the SQL and re-binds the parameters from scratch (the
   engine has no statement handles in `pdb.h` either). Loops that run
   the same SQL should expect parse-per-call cost.
3. **Not API-compatible with `Database` (SQLite).** Different result
   shapes (`execute` returns a map, not `DbResult{changes,last_id}`),
   no rowid/changes reporting, no DSN forms (plain paths only), no
   in-memory mode, no prepared-statement API, no `migrate`/`table_exists`
   helpers. The two modules are independent — `Database` is unchanged
   and keeps using SQLite.
4. **POSIX only** — off by default on Windows.
5. **One connection per file per process** (exclusive lock); the engine
   is not multi-thread safe.
6. **Youthful engine.** Edge cases are not exhaustively validated
   upstream; the SQL subset is smaller than SQLite's.

## Tests and CI

| what | where |
|---|---|
| module suite: create/insert/read with `?`, param types, injection-as-data, multi-statement, commit/rollback/abort, bulk rows (GC rooting), BUSY, reopen + persistence, stale handles, error kinds | `tests/pooriadb_test.pooria` — picked up by `por test tests`, re-run under `POR_GC_STRESS=1` by `tests/stdlib.sh` |
| guards: no `sqlite` in the engine, doctor reports the backend, suite passes | `tests/pooriadb.sh` (CI: build-and-test job) |
| opt-out build (`POR_POORIADB=0`) + suites (pooriadb skips itself) | CI job `pooriadb-opt-out` |
| ASan/UBSan + leak detection over the engine and addon | CI job `asan` (`make test-asan`) |
| generated VS Code catalog (16 modules) | `cd vscode && npm run gen:stdlib`, CI sync check |
