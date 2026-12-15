# Registries

A registry is a static tree of JSON documents plus release artifacts.
It can be served over HTTP(S) or read straight from a local directory —
the client (`src/registry.c`) treats `file://` URLs and plain paths as
first-class, which is how the test suite runs a full mock registry with
no network.

## Layout

```
<registry root>/
  index.json
  packages/
    <name>/
      package.json
      versions.json
  releases/                      (conventional, not required)
    <name>/<name>-<version>.ppkg
```

### `index.json`

```json
{
  "registryVersion": 1,
  "name": "my-registry",
  "updated": "2026-12-13T00:00:00Z",
  "packages": [
    {
      "name": "hello",
      "description": "greetings",
      "keywords": ["greet"],
      "latest": "1.2.0",
      "versions": ["1.0.0", "1.1.0", "1.2.0"]
    }
  ]
}
```

### `packages/<name>/package.json`

```json
{
  "name": "hello",
  "description": "greetings",
  "keywords": ["greet"],
  "homepage": "https://example.test/hello",
  "repository": "https://github.com/owner/hello",
  "latest": "1.2.0",
  "versions": ["1.0.0", "1.1.0", "1.2.0"]
}
```

### `packages/<name>/versions.json`

```json
{
  "name": "hello",
  "versions": [
    {
      "version": "1.2.0",
      "sha256": "<64 lowercase hex chars — REQUIRED>",
      "url": "https://github.com/owner/hello/releases/download/hello-1.2.0/hello-1.2.0.ppkg",
      "repository": "https://github.com/owner/hello",
      "dependencies": { "other": "^1.0.0" },
      "pooria": ">=0.1.0",
      "released": "2026-12-13T00:00:00Z",
      "yanked": false
    }
  ]
}
```

Fields the client enforces: `version` (valid semver), `sha256` (exactly
64 lowercase hex characters), `url` (non-empty). `dependencies`,
`repository`, `pooria` (a valid range), `released` and `yanked` are
optional. A `yanked` version is never selected by the resolver.

Validation: `por validate <dir-or-file>` checks `index.json`,
`package.json` and `versions.json` against these schemas (and, when the
file lives under `…/packages/<name>/`, that the embedded `name` matches
the directory). The same validators run in
`.github/workflows/package-validation.yml`.

## Selection precedence

`--registry` > `$POORIA_REGISTRY` > project `pooria.json` `registry` >
`$POORIA_HOME/config.json` `registry` >
`https://raw.githubusercontent.com/xpoorib/pooria-packages/main`.

`por install|remove|update --registry <url>` persists the choice into
the project manifest so subsequent commands behave identically.

> **Note:** the default repository above is the intended public
> registry, but it may not exist yet. Until it does, run your own
> registry (below) and pass `--registry`.

## Caching and offline

* Every fetched document is mirrored under
  `$POORIA_HOME/registry/<mirror of the base URL>` and reused when the
  network fails (a warning is printed) or when offline.
* Artifacts are cached at
  `$POORIA_HOME/cache/packages/<name>/<version>/<name>-<version>.ppkg`
  and re-hashed before use; a corrupted cache entry is dropped and
  re-downloaded, and the download itself is always verified against the
  expected SHA-256.
* `POORIA_OFFLINE=1` (or `"offline": true` in `config.json`) forbids
  network access entirely; a missing cache entry is an error telling you
  to run once online.

## Building a registry

1. In each package directory: `por publish` →
   `dist/<name>-<version>.ppkg` + `.sha256` + `release.json`.
2. Copy the archives into `releases/<name>/` of your registry tree.
3. Write `index.json`, `packages/<name>/package.json` and
   `versions.json` — `release.json` gives you every field you need
   (`sha256`, `repository`, `pooria`, …); `dependencies` come from the
   package's `pooria.json`.
4. Check it: `por validate /path/to/registry`.
5. Serve the tree (any static file server, or a git repository served
   via `raw.githubusercontent.com`) and point clients at it.

`por publish --upload` uploads the archive to the GitHub Release named
`<name>-<version>` of the package's `repository` (requires an
authenticated `gh`); the URL pattern above matches that layout.

## Local/mock registry (how the tests do it)

```sh
por init demo && cd demo
por install hello --registry /path/to/registry    # local path works
por install hello --registry file:///path/to/registry   # or file://
```

`tests/package.sh` builds such a registry from `por publish` output and
runs the whole lifecycle (install, verify, offline, corruption,
conflicts) without any network or token.

## `registry-sync` workflow template

`.github/workflows/registry-sync.yml` is a **template**: it validates
`registry/**` documents on demand and leaves the actual push step as an
explicit TODO for whoever owns the registry repository (it needs
permissions this repository must not grant itself). Copy it into the
registry repository, add the sync step there, and keep the default run
as `dry_run: true`.
