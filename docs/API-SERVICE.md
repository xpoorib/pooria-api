# POORIA Language API (`api/`)

A REST API **dedicated to the POORIA language**: every endpoint serves
language data or language work, the whole service persists in SQLite,
and POORIA programs reach it through their own HTTP client. The
connection chain this repository ships end to end:

```
POORIA program (api/client.por)  --HTTP-->  POORIA Language API (api/server.por)  --SQL-->  SQLite
                                         \--fork/exec-->  por check | por run | por docs
```

Development-grade service — loopback binding, no authentication, it
runs submitted code. Like `examples/*` in the language project: proof
of the stack working together, not production hosting.

## Files

| file | role |
|---|---|
| `api/server.por` | the service: App framework + Database + compiler jobs |
| `api/client.por` | POORIA client library — the language → API connection |
| `api/demo.por` | scripted tour through the client (golden transcript) |
| `api/envelope.por` | `{ok,data}` / `{ok,error}` envelope helpers + error handler |
| `tests/api.sh` | 41 checks: protocol, CRUD, jobs, demo, restart, 501 path |

## Run

```sh
# from the repository root (the default compiler path is ./por)
POR_API_PORT=8787 POR_API_DB=/tmp/api.db por run api/server.por
# in another shell:
POR_API_BASE=http://127.0.0.1:8787 por run api/demo.por
```

Configuration (environment):

| variable | default | meaning |
|---|---|---|
| `POR_API_HOST` | `127.0.0.1` | bind address |
| `POR_API_PORT` | `8787` | port; `0` = ephemeral (the server prints the bound port) |
| `POR_API_DB` | `pooria-api.db` | SQLite file; a sibling `<db>-scratch/` holds compiler-job files |
| `POR_API_RUN_TIMEOUT_MS` | `10000` | upper bound for one run job |
| `POR_API_DISABLE_EXEC` | `0` | `1` = compiler endpoints answer `501 unsupported` |
| `POR_API_POR` | `./por` | `por` binary used for `check`/`run`/`docs` jobs (the language's `System.argv0()` is the *script* path, so the binary cannot be discovered from inside) |

## Envelope contract

Every response is an envelope (aligned with the JSON API layer of the
language project, `docs/language-spec.md` §12.13):

```json
{"ok": true,  "data": …}
{"ok": false, "error": {"code": "…", "message": "…"}}
```

Error codes: `bad_request` (400 — malformed JSON, bad `:id`, faults),
`validation` (422 — `App.validate` rules), `not_found` (404), `internal`
(500 — messages never leaked), `unsupported` (501 — compiler endpoints
disabled). `204` (delete) has an empty body. The framework's hardcoded
`405 method not allowed` reply is the one non-envelope response
(`{"error":"method not allowed"}` plus an `Allow` header).

## Endpoints

| method | path | body | success | errors |
|---|---|---|---|---|
| GET | `/api/health` | – | 200 `{status:"up"}` | – |
| GET | `/api/version` | – | 200 `{language, version, api}` | – |
| GET | `/api/modules` | – | 200 `[{name, source, functions:[{name, signature}]}]` (15 modules) | 501 |
| GET | `/api/programs` | – | 200 `[program…]` ordered by id | – |
| POST | `/api/programs` | `{name, source}` | 201 `program` | 400/422 |
| GET | `/api/programs/:id` | – | 200 `program` | 400/404 |
| PUT | `/api/programs/:id` | `{name?, source?}` | 200 `program` | 400/404/422 |
| DELETE | `/api/programs/:id` | – | 204 empty | 400/404 |
| POST | `/api/programs/:id/run` | `{timeout_ms?}` | 200 `{run_id, exit_code, timed_out, stdout, stderr, duration_ms}` | 400/404/501 |
| GET | `/api/programs/:id/runs` | – | 200 `[run…]` (oldest first) | 400/404 |
| POST | `/api/check` | `{source}` | 200 `{ok, diagnostics:[…]}` | 400/422/501 |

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
stored value; an explicit `null` fails as `required`.

## Client usage (language → API)

```pooria
use "api/client.por".

let r be client.save_program("http://127.0.0.1:8787", "hello", "print(42).").
# r = {"ok": Bool, "status": Int, "data": Any, "error": {code, message}}
if r["ok"] == true then
  let d as Map[Any, Any] be r["data"].
  print("saved " + to_text(d["id"])).
end
```

`api/demo.por` walks the whole surface (health, version, save, list,
get, check ×2, run, update, re-run, history, delete, 404) and prints a
deterministic transcript that `tests/api.sh` compares byte for byte.

## Tests

```sh
bash tests/api.sh        # also part of `make test` and `make test-asan`
```

41 checks in four phases: static `por check` of all four modules; the
envelope protocol over real sockets (curl) incl. 400/404/405/422/204,
check diagnostics with `<source>` rewriting, run + timeout + history,
delete cascades; **restart on the same database** (persistence of
programs *and* runs); the client/demo golden transcript; and the
`POR_API_DISABLE_EXEC=1` 501 path.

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
