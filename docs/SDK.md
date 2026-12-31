# POORIA SDK — command reference

`por` is the single toolchain binary: compiler, package manager, SDK
commands and database CLI. Every command exits `0` on success, `1` on
failure, `2` on usage errors unless noted.

## Language toolchain

| Command | Description |
|---|---|
| `por run <file.pooria>` | Compile and execute a program. Arguments after the path become `System.args()`. Legacy `.por` source files are also accepted. |
| `por run <file.pbc>` | Execute verified bytecode. |
| `por build <file.pooria> [-o out.pbc]` | Compile to `.pbc` (verifies on load). Legacy `.por` input names produce the corresponding `.pbc` name. |
| `por check <file.pooria>` | Parse, type-check and verify without running. Legacy `.por` source files are also accepted. |
| `por test [paths...]` | Run `*_test.pooria` and legacy `*_test.por` programs found under each path (default `.`). Flags: `-v`, `--json`. |
| `por fmt [--check] <path>` | Format source in place; comments preserved. Directory discovery includes `.pooria` and legacy `.por`; `--check` lists unformatted files (exit 1). |
| `por dis <file>` | Disassemble `.pooria`, legacy `.por`, or `.pbc`. |
| `por repl` | Interactive REPL (declarations persist). |
| `por version` | Print the version. |

## Package manager

`por init`, `por install [name[@range]]`, `por add <name[@range]>`
(alias of install with manifest update), `por remove <name>`,
`por update [name]`, `por list`, `por search <query>`, `por info <name>`,
`por verify`, `por publish [--upload]`, `por validate [paths...]`.

See `docs/package-manager.md` for ranges, lockfile, registries, offline
mode and the `pooria.json` manifest.

`por init <dir>` scaffolds:

```
<dir>/pooria.json        name (sanitised from the directory), version 0.1.0
<dir>/src/main.pooria    minimal "Hello, POORIA!" program
<dir>/pooria.lock        empty lockfile
```

The generated `src/main.pooria` is valid POORIA (# comments only) and
passes `por check`.

## SDK commands

### `por dev`

```
por dev [entry] [--watch] [-- args...]
```

Compiles and runs the project entry point. Entry resolution order:
explicit `entry` argument → the `main` field of `pooria.json` → `src/main.pooria`
→ `src/main.por` → `main.pooria` → `main.por`. Arguments after `--` are
passed to the program (`System.args()`). `--watch` polls the entry file's
mtime once per second and re-runs on change (Ctrl-C to stop).

### `por serve`

```
por serve [dir] [--port N] [--host ADDR]
```

Serves static files from `dir` (default `.`) over HTTP/1.1. Defaults:
`--host 127.0.0.1`, `--port 8080`. Behaviour (implemented in
`ext/web_server.c`, no dependencies):

- `GET` and `HEAD` only (`405` otherwise); `HTTP/1.0` and `HTTP/1.1`.
- Paths are percent-decoded, then rejected with `403` if any segment is
  `..` or contains a backslash/control byte; a leading `/` is stripped.
- Directory requests serve `index.html`; missing files return `404`.
- `Content-Type` from a fixed extension table, `Content-Length`,
  `Cache-Control: no-cache`, `X-Content-Type-Options: nosniff`,
  `Connection: close`.
- Binds with `SO_REUSEADDR`, accepts with `poll(2)` so Ctrl-C works.
- Logs `serving <dir> on http://host:port` at startup; one connection is
  handled at a time (blocking per-request file send — it is a development
  static server, not a production web server).

### `por docs`

```
por docs [paths...] [-o DIR] [--json]
```

Extracts documentation from `#` comment lines directly above top-level
`function` / `type` declarations (natives are included only when they
carry a doc comment). With no paths it scans `.pooria` and legacy `.por`
files under `lib/` and `src/`.
Output:

- Markdown by default: one `# Module` section per file with a fenced
  `pooria` signature and the attached comment.
- `--json`: `{module, source, items: [{kind, name, signature, doc}]}`.
- `-o DIR`: writes `DIR/<Module>.md` (or `.json`) per source file and
  prints `wrote <path>` lines.

### `por doctor`

Checks the toolchain and environment, printing one line per check
(`[ok]` / `[--]`) and a summary; exit code 0 when all pass, 1 otherwise:

- compiler version;
- whether the current directory is in a project (`pooria.json` parses,
  `pooria.lock` present);
- `HOME`, `POORIA_HOME`, TLS CA bundle environment;
- extension capabilities probed by native names: filesystem, database
  (sqlite), crypto (mbedtls), networking, TLS, web, async, ui, system.
  This reflects the actual binary — a build with `POR_TLS=0` reports TLS
  as unavailable.

### `por db`

```
por db create  <file.db>
por db status  <file.db>
por db tables  <file.db>
por db query   <file.db> <sql>
por db exec    <file.db> <sql>
por db migrate <file.db> <migrations.sql>
```

Uses the embedded SQLite backend through the same backend vtable as the
`Database` module.

- `create` — opens/creates the file (SQLite creates the file on open) and
  ensures the `_pooria_migrations` table exists. Prints `created <path>`.
- `status` — prints each table with its row count and the highest
  migration version.
- `tables` — lists table names (TSV with a `name` header).
- `query` — runs a statement and prints rows as tab-separated columns
  with a header row. BLOBs print as `<blob N bytes>`, NULL as `NULL`.
- `exec` — runs one statement; prints `changes=<n> last_id=<n>`.
- `migrate` — parses blocks marked `-- @migration <version> <name>`
  followed by SQL up to the next marker (a plain `.sql` file with no
  markers is applied as migration 1). Each pending migration runs in a
  transaction and is recorded in `_pooria_migrations`; already-applied
  versions are skipped (idempotent). Prints `applied migration <v>
  (<name>)` lines and `N migration(s) applied`.

### `por lint`

```
por lint [paths...]
```

Static style checks over `.pooria` and legacy `.por` files (default: recursive scan
of `lib/` and `src/`): trailing whitespace, tab characters, lines over
120 characters. Prints `<file>:<line>: warning: ...` and exits 1 when any
issue is found; `no issues found` (exit 0) when clean. This is a style
linter, not a type checker — use `por check` for semantic errors.

### `por clean`

```
por clean [--dist]
```

Removes `build/` and `out/` under the project root and every `*.pbc`
file under it; `--dist` also removes `dist/`. Prints `removed <path>` per
item or `nothing to clean`.

## Exit codes summary

| Code | Meaning |
|---|---|
| 0 | success |
| 1 | command failed (compile error, runtime error, lint findings, doctor problems, missing file) |
| 2 | usage error (unknown option, missing argument, unknown command) |

## Not shipped (explicitly listed as unavailable)

`por pkg`, `por dbg`, `por lsp` print
`por <cmd>: not available in this release (see ROADMAP.md)` and exit 2.
They are not stubbed to look functional.
