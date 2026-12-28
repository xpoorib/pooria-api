# POORIA Language API

A REST API dedicated to the POORIA language: POORIA programs talk to it
over HTTP (`client.pooria`), it persists to SQLite and runs `por check` /
`por run` / `por docs` / `por fmt` jobs on demand. It also exposes the
full language-intelligence surface an LSP server needs (completion,
hover, signature help, definition, references, rename, symbols, code
actions, symbol search, structured diagnostics) — start at
`GET /api/capabilities`; the intended consumer is
[pooria-lsp](https://github.com/xpoorib/pooria-lsp).

```sh
# from the repository root
POR_API_PORT=8787 POR_API_DB=/tmp/api.db por run api/server.pooria
POR_API_BASE=http://127.0.0.1:8787 por run api/demo.pooria
```

Full documentation — endpoints, envelopes, configuration, limitations —
in [`docs/API-SERVICE.md`](../docs/API-SERVICE.md). Tests:
`bash tests/api.sh` (part of `make test`).
