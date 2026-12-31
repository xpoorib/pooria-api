# POORIA Language API (`api/`)

A REST API **dedicated to the POORIA language**: every endpoint serves
language data or language work, the whole service persists in SQLite,
and POORIA programs reach it through their own HTTP client. The
connection chain this repository ships end to end:

```
POORIA program (api/client.pooria)  --HTTP-->  POORIA Language API (api/server.pooria)  --SQL-->  SQLite
                                         \--fork/exec-->  por check | por run | por docs | por fmt
```

Development-grade service — loopback binding, no authentication, it
runs submitted code. Like `examples/*` in the language project: proof
of the stack working together, not production hosting.

## Repository responsibility and overlap

This checkout is the **POORIA ecosystem distribution**, not merely a thin
HTTP wrapper. Its operational API responsibility is the `api/` service:
program persistence, compiler jobs, diagnostics, and language-intelligence
endpoints. The same tree also bundles the compiler, VM, standard library,
package manager, native extensions, and VS Code tooling used by that service.

A source comparison with `xpoorib/pooria-language` found substantial
overlap in compiler/runtime/package-manager code and in the editor tooling.
It is **not safe to delete those trees as an isolated cleanup**: this API
imports ecosystem modules such as `App`, `Database`, and `System`, which are
not interchangeable with the current `pooria-language` module set, and the
bundled test suites exercise them directly.

Recommended long-term boundary: keep `pooria-language` as the canonical
language/compiler repository and make `pooria-api` the ecosystem service
layer, consuming a pinned compiler toolchain; ecosystem modules should be
owned by their component repositories rather than copied into the language
repository. Until that migration is planned and tested, this checkout must
be treated as a standalone ecosystem distribution. Splitting or removing
duplicated trees is a separate dependency and release migration, not a safe
local edit. No destructive deduplication is performed by this API audit.

## Files

| file | role |
|---|---|
| `api/server.pooria` | the service: App framework + Database + compiler jobs |
| `api/client.pooria` | POORIA client library — the language → API connection |
| `api/demo.pooria` | scripted tour through the client (golden transcript) |
| `api/envelope.pooria` | `{ok,data}` / `{ok,error}` envelopes, validation `fields`, and error handler |
| `api/lsp.pooria` | language intelligence: positions, declarations, completion, hover, signature, definition, references, rename, symbols, code actions, search, and diagnostic parsing; signature/code actions/search and `use` completion remain structural |
| `api/sem.pooria` | semantic bridge: `sem_request` native (compiler AST + sema), v1-shape mapping, document sync |
| `src/semquery.c`, `ext/sem_ext.c` | the compiler-side semantic query engine (occurrence/scope model, stable ids, incremental sessions) |
| `tests/api.sh` | 129 checks: protocol, CRUD, jobs, LSP surface, semantic engine, demo, restart, 501 path |

## Run

```sh
# from the repository root (the default compiler path is ./por)
POR_API_PORT=8787 POR_API_DB=/tmp/api.db por run api/server.pooria
# in another shell:
POR_API_BASE=http://127.0.0.1:8787 por run api/demo.pooria
```

Configuration (environment):

| variable | default | meaning |
|---|---|---|
| `POR_API_HOST` | `127.0.0.1` | bind address |
| `POR_API_PORT` | `8787` | port; `0` = ephemeral (the server prints the bound port) |
| `POR_API_DB` | `pooria-api.db` | SQLite file; a sibling `<db>-scratch/` holds compiler-job files |
| `POR_API_RUN_TIMEOUT_MS` | `10000` | upper bound for one run job |
| `POR_API_DISABLE_EXEC` | `0` | `1` = compiler endpoints answer `501 unsupported` |
| `POR_API_POR` | `./por` | `por` binary used for `check`/`run`/`docs`/`fmt` jobs (the language's `System.argv0()` is the *script* path, so the binary cannot be discovered from inside) |

## Envelope contract

Every response is an envelope (aligned with the JSON API layer of the
language project, `docs/language-spec.md` §12.13):

```json
{"ok": true,  "data": …}
{"ok": false, "error": {"code": "…", "message": "…"}}
```

Error codes: `bad_request` (400 — malformed JSON, a non-object JSON body,
bad `:id`, faults), `validation` (422 — field rules), `not_found` (404),
`internal` (500 — messages never leaked), `unsupported` (501 — compiler
endpoints disabled). Validation errors retain `code` and `message` and may
add `error.fields`, a field-to-message object, for clients that want
structured validation details. A JSON `null` body is a `400`
(`request body must be a JSON object`); a zero-length body retains the
legacy empty-object behavior for optional routes. `204` (delete) has an
empty body. The
framework's hardcoded `405 method not allowed` reply is the one
non-envelope response (`{"error":"method not allowed"}` plus an `Allow`
header).

## Endpoints

| method | path | body | success | errors |
|---|---|---|---|---|
| GET | `/api/health` | – | 200 `{status:"up"}` | – |
| GET | `/api/version` | – | 200 `{language, version, api, contract_version}` (`api` remains legacy `"1"`; contract is `"2.0"`) | – |
| GET | `/api/capabilities` | – | 200 LSP contract: coordinates, feature→endpoint map, keywords, prelude, builtin types, limits | – |
| GET | `/api/modules` | – | 200 `[{name, source, functions:[{name, signature, doc, line}], types:[…]}]` (16 modules, 0-based `line`) | 501 |
| GET | `/api/programs` | – | 200 `[program…]` ordered by id | – |
| POST | `/api/programs` | `{name, source}` | 201 `program` | 400/422 |
| GET | `/api/programs/:id` | – | 200 `program` | 400/404 |
| PUT | `/api/programs/:id` | `{name?, source?}` | 200 `program` | 400/404/422 |
| DELETE | `/api/programs/:id` | – | 204 empty | 400/404 |
| POST | `/api/programs/:id/run` | `{timeout_ms?}` | 200 `{run_id, exit_code, timed_out, stdout, stderr, duration_ms}` | 400/404/422/501 |
| GET | `/api/programs/:id/runs` | – | 200 `[run…]` (oldest first) | 400/404 |
| POST | `/api/check` | `{source}` | 200 `{ok, diagnostics:[{line, col, severity, message, raw, parsed}]}` (0-based) | 400/422/501 |
| POST | `/api/lsp/sync` | `{root?, documents?: [{uri, text, version?}], remove?: [uri]}` | 200 `{docs, versions, engine}`; updates the semantic document session | 400/422 |
| POST | `/api/completion` | `{source, line, col}` | 200 `{line, col, prefix, context, items:[{label, kind, detail, documentation, module}]}` | 400/422 |
| POST | `/api/hover` | `{source, line, col}` | 200 `{found, word, kind, signature, documentation, module, source, line, col}` | 400/422 |
| POST | `/api/signature` | `{source, line, col}` | 200 `{found, name, signature, documentation, module, active_parameter}` | 400/422 |
| POST | `/api/symbols` | `{source}` | 200 `[{kind, name, line, col, indent, detail}]` document outline | 400/422 |
| POST | `/api/definition` | `{source, line, col}` | 200 `{found, word, kind, source, line, col}` (`source`: `<document>` / `lib/X.pooria` / `""`) | 400/422 |
| POST | `/api/references` | `{source, line, col}` | 200 `{word, count, references:[{line, col}]}` | 400/422 |
| POST | `/api/rename` | `{source, line, col, new_name}` | 200 `{ok, word, new_name, count, edits:[{line, col, length, new_text}]}` | 400/422 |
| POST | `/api/format` | `{source}` | 200 `{ok, source, diagnostics}` (canonical `por fmt` output) | 400/422/501 |
| POST | `/api/code_actions` | `{source, diagnostics?}` | 200 `{actions:[{title, kind, message, edits:[…]}]}` (quick fixes for `undefined name 'X'`) | 400/422 |
| GET | `/api/symbols/search` | `?q=` | 200 `{query, results:[{name, kind, module, source, line, detail}]}` (stdlib + stored programs, cap 100) | 400 |

`program` = `{id, name, source, created_ms, updated_ms}` (timestamps in
epoch ms). A run writes the program's source to the scratch directory,
executes `por run`/`por check` with a timeout, and stores the outcome;
the scratch path is rewritten to `<source>` inside captured output.
`stdout`/`stderr` are capped at 32 KiB. `timeout_ms` on the run
endpoint (100…`POR_API_RUN_TIMEOUT_MS`) bounds a single job: a timed-out
run returns `exit_code: -1, timed_out: true`, never hangs the server,
and is still recorded in the database. Jobs execute sequentially —
`System.exec` blocks the event loop.

Validation rules on create/update: `name` required Text ≤ 80 chars,
`source` required Text ≤ 200 000 chars. On `PUT`, absent keys keep the
stored value; an explicit `null` fails as `required`, and a body containing
neither `name` nor `source` is rejected instead of performing a no-op
update. All JSON request bodies must be objects; arrays and scalar bodies
receive a 400 `bad_request` envelope.

`timeout_ms` on the run endpoint must be an `Int` in the inclusive range
100…`POR_API_RUN_TIMEOUT_MS`; invalid types or ranges return 422 with
`error.fields.timeout_ms`. Positional `line`/`col` values accept integers
and integer-like text/Num inputs for compatibility, but are normalized to
`Int` before use; fractional or negative values return 422 with structured
fields. The v2 `documents` field is a list of at most 128 objects, each with
text `uri` and `text` fields and an optional integer `version`; an omitted
version preserves an existing document's version (new documents use `0`).
`remove` is a list of non-empty text URIs. Invalid v2 metadata returns 422 rather than
being coerced or silently discarded. Native semantic safety/state failures
(unsafe paths, unwritable scratch files, or a missing entry document) remain
400 `bad_request`; malformed field shapes are rejected as 422 before that boundary.

## LSP surface (for `pooria-lsp`)

`GET /api/capabilities` is the machine-readable contract an LSP server
should read at `initialize`. Feature mapping:

| LSP feature | endpoint | notes |
|---|---|---|
| `textDocument/publishDiagnostics` | `POST /api/check` | real `por check`; `line`/`col` 0-based, `end` position = client-side |
| `textDocument/completion` | `POST /api/completion` | semantic engine (AST + scope analysis); `context` = `default` \| `member` (`Mod.`) \| `use`; default items = visible declarations + keywords + prelude (merged, v1 parity); member items = exported members of a module/record receiver with sema types |
| `textDocument/hover` | `POST /api/hover` | semantic engine: signature + type from sema, declaration location, stable `id`, LSP `range` of the occurrence; prelude/builtin docs from the boot cache; local declarations carry their `#` doc comment |
| `textDocument/signatureHelp` | `POST /api/signature` | innermost call around the cursor (current line + up to 20 lines back), `active_parameter` = depth-0 comma count (structural; not yet sema-backed) |
| `textDocument/documentSymbol` | `POST /api/symbols` | flat list; nest children client-side by `indent`; items carry `id`, `range`, `type` |
| `textDocument/definition` | `POST /api/definition` | semantic binding of the occurrence under the cursor (scope analysis, cross-file); prelude/builtin types report `found:true, line:-1` (no location) |
| `textDocument/references` | `POST /api/references` | all synced documents (cross-file), declaration + type-annotation occurrences, `is_decl`/`length`/`range`/`uri` per entry; comments and strings are not occurrences |
| `textDocument/documentHighlight` | **client-side / adapter over `/api/references`** | the optional `pooria-lsp` bridge does not delegate highlights; its structural analyzer handles them |
| `textDocument/rename` | `POST /api/rename` | whole-identifier `TextEdit`s across all synced documents; refuses on scope conflicts or unresolved same-name occurrences; invalid identifiers -> 400 |
| `textDocument/formatting` | `POST /api/format` | the real `por fmt` (canonical output; no indent options) |
| `textDocument/codeAction` | `POST /api/code_actions` | quick fixes for `undefined name 'X'` -> `Add 'use M.'` (stdlib only) |
| `workspace/symbol` | `GET /api/symbols/search` | stdlib + programs stored in this API |
| `initialize` capabilities | `GET /api/capabilities` | coordinates, feature map, keywords/prelude/types, limits, `contract_version`, `semantic` engine block |
| `semanticTokens`, `foldingRange`, `inlayHints` | **client-side** | need the client's own lexer/workspace index (as the VS Code extension already does); `documentHighlight` is also client-side unless an adapter is added |

Positions: **all 0-based**; columns are **UTF-8 byte offsets**
(`positionEncoding: "utf-8-bytes"` — tell the client if the document may
contain non-ASCII characters). The analysis endpoints never fork the
compiler (the stdlib index is cached at boot), so they are safe to call
per keystroke; `/api/check` and `/api/format` do fork `por` and run
sequentially.

## Semantic engine (contract v2)

The six positional endpoints — `/api/completion`, `/api/hover`,
`/api/definition`, `/api/references`, `/api/rename`, `/api/symbols` —
are answered by the **real POORIA compiler**: `src/semquery.c` builds an
occurrence/scope model over the parser AST plus sema results
(`ext/sem_ext.c` exposes it as the in-process `sem_request` native;
`api/sem.pooria` maps the JSON payloads onto the v1 response shapes).

- **Request contract (v1 unchanged, v2 additive).** The v1 body
  (`source`, `line`, `col`, `new_name`) is authoritative; optional
  additions: `uri` (document identity, defaults to `<inline>`), `root`
  (workspace root for `use` path imports), `documents` (array of
  `{uri, text, version?}` — extra files of the workspace). `source`
  always names the entry document; its text is authoritative over a
  `documents` entry with the same uri. That matching entry's `version`
  is retained for the entry. If no version is supplied, an existing
  synced version is preserved; a new inline entry starts at version 0.
- **Responses keep every v1 field and shape** (including the top-level
  `symbols` list) and add: `engine` (`"sema"` / `"parse"`), `id`
  (stable symbol identifier `uri#container#kind#name#ordinal`), `range`
  (LSP `{"start":{"line","col"},"end":...}` of the declaration or
  occurrence), `type`, `signature`, `analysis` (`cached`, `versions`),
  and `diagnostics` when parsing/sema produced errors.
- **Incremental analysis.** `POST /api/lsp/sync` registers/removes
  documents and returns per-uri `versions`. The analysis session
  fingerprint covers every document URI, version, and content, while the
  exact-request result cache also includes the query position. An exact
  repeated request reports `analysis.cached: true`. Unchanged document
  state reuses the session; document updates and workspace-root changes
  invalidate cached results and rebuild it before the next query, so a
  sync cannot replay a stale cross-file answer. An explicit empty `root`
  clears the previous workspace root.
- **Multi-file.** `use "path.pooria".` imports resolve against the
  importing file's directory and the workspace `root`; members of
  imported modules resolve through the compiler's module semantics
  (cross-file definition/references/rename work on synced documents).
  Document URIs are mapped only inside the native scratch directory;
  parent (`..`) path segments and unrepresentable paths are rejected
  instead of permitting writes outside that directory.
- **Position rules.** `line`/`col` are 0-based, cols are UTF-8 byte
  offsets; a position resolves to the exact token occurrence at the
  cursor (identifier/member/annotation name spans), with a
  word-under-cursor fallback for positions on whitespace.

Honest engine limitations (also advertised in `GET /api/capabilities`
under `limits`):

- record-literal field names (`Point { x: 1 }`) are not position-indexed
  (the compiler stores them as plain strings), so hover/definition/
  references on a literal's field name fall back to nothing;
- `Any`/`Error`-typed receivers yield no member completions (`Error`
  exposes only `message`/`kind` on hover); member completion needs a
  static module or record type;
- renaming a bare `use Name.` module binding is refused (it would
  rewrite the import form); rename is also refused while any same-name
  occurrence in the session fails to resolve (sema-error code);
- annotation occurrences in code that fails semantic analysis resolve to
  no target (they still appear as occurrences);
- keyword/prelude completion entries and `use`-line module-name
  completion come from the API's static tables, not the semantic engine
  (`engine` is `"structural"` for the `use` case);
- `/api/signature`, `/api/code_actions`, `/api/symbols/search` remain
  structural (documented per endpoint).

## Client usage (language → API)

```pooria
use "api/client.pooria".

let r be client.save_program("http://127.0.0.1:8787", "hello", "print(42).").
# r = {"ok": Bool, "status": Int, "data": Any, "error": {code, message}}
if r["ok"] == true then
  let d as Map[Any, Any] be r["data"].
  print("saved " + to_text(d["id"])).
end
```

`api/demo.pooria` walks the whole surface (health, version, save, list,
get, check ×2, run, update, re-run, history, delete, 404) and prints a
deterministic transcript that `tests/api.sh` compares byte for byte.

## Tests

```sh
bash tests/api.sh        # also part of `make test` and `make test-asan`
```

129 checks in seven phases: static `por check` of all five modules; the
envelope protocol over real sockets (curl) incl. 400/404/405/422/204,
structured validation fields, non-object bodies, check diagnostics with
`<source>` rewriting, run + timeout validation + history, delete
cascades; **restart on the same database** (persistence of programs
*and* runs); **the LSP surface** (capabilities, structured diagnostics,
completion member/use/local/keyword paths, hover over
stdlib/prelude/builtin/local, signature `active_parameter` and normalized
positions, symbols, definition local/stdlib/prelude, references, rename
incl. rejection of invalid identifiers, canonical + failing format, code
actions, modules `doc`/`line`, stdlib/module/program search, position
validation); **the semantic engine** (multi-file sync, cross-file
definition/references/rename with stable ids and LSP ranges, incremental
`analysis.cached` behaviour and sync invalidation, traversal rejection,
comment/string occurrences excluded, rename conflict refusal, parameter
hovers); the client/demo golden transcript; and the
`POR_API_DISABLE_EXEC=1` path (501 for compiler endpoints, analysis
endpoints keep working degraded).

## Limitations

- No authentication/authorization, no CORS, no rate limiting — loopback
  only. The `405` reply is the framework's shape, not an envelope.
- Submitted code runs as the server's user with a timeout but no
  sandbox; do not expose this port publicly.
- On builds without child processes (Windows) the compiler endpoints
  answer `501` at boot-time probe time; CRUD still works.
- `GET /api/modules` depends on `por docs lib --json` emitting
  top-level objects separated by `}\n{` — the parse degrades to a 500
  if that format ever changes.
- The six positional LSP endpoints are answered by the real compiler's
  AST + semantic analysis (contract v2); see the honest engine
  limitations in the LSP section (record-literal field positions,
  dynamic `Any`/`Error` receivers, module-binding rename, rename on
  unresolved code, static keyword/prelude tables). `/api/signature`,
  `/api/code_actions` and `use`-line module completion stay structural
  and say so in their responses.
- The semantic document session is in memory. Restarting the API loses
  synced documents, versions, and cached analyses; persisted program rows
  and run history are unaffected.
- Multi-document semantic sync is not a global transaction. If a later
  scratch write fails, earlier successful document updates can remain;
  native errors invalidate cached results, and clients should retry the sync.
- The bundled compiler and ecosystem modules are coupled to this
  distribution. `POR_API_POR` can select another executable, but the API
  is not a drop-in client of the different `pooria-language` module set;
  see **Repository responsibility and overlap** above.
- The optional `pooria-lsp` bridge currently delegates completion, hover,
  signature help, and formatting. Its other navigation and workspace
  features remain in the LSP client; this service does not claim that
  bridge is a complete semantic LSP implementation.
- `POST /api/format` formats canonically only (the `por fmt` default
  indent); syntax errors come back as `ok:false` + diagnostics, not 4xx.
