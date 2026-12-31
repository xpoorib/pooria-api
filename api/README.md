# POORIA Language API

A REST API dedicated to POORIA language work: POORIA programs talk to it
over HTTP (`client.por`), it persists programs and runs in SQLite, and it
runs `por check` / `por run` / `por docs` / `por fmt` jobs on demand.

This repository is the **POORIA ecosystem distribution**, not a thin
standalone client of `pooria-language`. The bundled compiler, runtime,
standard library, native extensions, package manager, and editor tooling
are used by the service and its tests. See
[Repository responsibility and overlap](../docs/API-SERVICE.md#repository-responsibility-and-overlap)
before removing or replacing any of those components.

The service exposes an LSP-oriented surface. The six positional analysis
endpoints use the compiler AST + semantic engine (contract `2.0`, additive
over the legacy `api: "1"` contract); signature help, code actions, symbol
search, and `use`-line completion remain structural and are identified as
such by capabilities and documentation.

```sh
# from the repository root
POR_API_PORT=8787 POR_API_DB=/tmp/api.db por run api/server.por
POR_API_BASE=http://127.0.0.1:8787 por run api/demo.por
```

Start with `GET /api/capabilities` for the machine-readable feature map,
coordinates, limits, and semantic limitations. The optional
[pooria-lsp](https://github.com/xpoorib/pooria-lsp) bridge currently
delegates completion, hover, signature help, and formatting; its other
features remain in the LSP client.

Full documentation — endpoints, envelopes, validation, versioning,
configuration, and limitations — is in
[`docs/API-SERVICE.md`](../docs/API-SERVICE.md). Tests:
`bash tests/api.sh` (part of `make test`).
