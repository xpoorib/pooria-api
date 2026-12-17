# POORIA Language API

A REST API dedicated to the POORIA language: POORIA programs talk to it
over HTTP (`client.por`), it persists to SQLite and runs `por check` /
`por run` / `por docs` jobs on demand.

```sh
# from the repository root
POR_API_PORT=8787 POR_API_DB=/tmp/api.db por run api/server.por
POR_API_BASE=http://127.0.0.1:8787 por run api/demo.por
```

Full documentation — endpoints, envelopes, configuration, limitations —
in [`docs/API-SERVICE.md`](../docs/API-SERVICE.md). Tests:
`bash tests/api.sh` (part of `make test`).
