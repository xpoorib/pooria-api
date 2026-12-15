# POORIA package manager

The package manager is part of the `por` CLI — there is no separate
binary. It installs dependencies from a configurable registry into the
project, records exactly what was installed in a lockfile, verifies every
artifact with SHA-256, and exposes installed packages to the compiler as
modules.

## Commands

| Command | Purpose |
| --- | --- |
| `por init [directory]` | Create `pooria.json`, `src/main.pooria`, `pooria.lock`, `.gitignore` |
| `por install [name[@version]] [--registry URL] [--offline]` | Add a dependency (with `name[@range]`) or sync everything in the manifest |
| `por remove <name> [--registry URL]` | Drop a dependency and prune its files |
| `por update [name] [--registry URL]` | Re-resolve within the declared ranges (unpinned for `name`, or for everything) |
| `por list` | List installed packages (reads `.pooria/packages/`) |
| `por search <query> [--registry URL]` | Search the registry index |
| `por info <name> [--registry URL]` | Show registry metadata and versions |
| `por verify` | Re-hash every installed file against `.integrity.json` and the lock |
| `por publish [--upload]` | Validate + pack `dist/<name>-<version>.ppkg` (+ `.sha256`, `release.json`); `--upload` publishes to GitHub Releases via the `gh` CLI |
| `por validate <path>…` | Validate `pooria.json`, `pooria.lock`, registry documents, or `.ppkg` archives |

Exit codes: `0` success, `1` a handled failure (with a `pooria: …`
message on stderr), `2` usage errors.

`por pkg` remains a reserved placeholder (see ROADMAP.md); the commands
above are flat, like the rest of the CLI.

## Quick start

```sh
por init my-app
cd my-app
por install hello --registry /path/to/registry   # or a URL
# src/main.pooria:
#   use hello.
#   print(hello.greet("world")).
por run src/main.pooria
por verify
```

## Project layout

```
my-app/
  pooria.json            manifest (name, version, deps, …)
  pooria.lock            resolved graph: versions, sources, sha256, registry
  src/…                  your code
  .pooria/
    packages/<name>/<version>/     installed package files (0644, no exec bits)
    packages/<name>/<version>/.integrity.json   per-file SHA-256 manifest
  dist/                  created by `por publish`
```

User-level state (cache, registry metadata mirror, config):

1. `$POORIA_HOME` if set, else
2. `$HOME/.pooria` (or `%USERPROFILE%\.pooria` on Windows), else
3. `./.pooria`

```
$POORIA_HOME/
  cache/packages/<name>/<version>/<name>-<version>.ppkg   verified artifacts
  registry/…                                             metadata mirror (offline)
  config.json                                            {"registry": …, "timeout": …, "offline": …, "maxBytes": …}
```

## Manifest (`pooria.json`)

Required: `name` (`^[a-z0-9]([a-z0-9._-]*[a-z0-9])?$`, ≤64 chars, no
`..`/`__`) and `version` (exact `X.Y.Z[-prerelease]`).

Optional: `description`, `license`, `repository` (required by
`por publish`; must be `https://github.com/OWNER/REPO`), `main`
(default `src/main.pooria`; relative, no `..`, no absolute paths),
`pooria` (compiler compatibility range vs `POR_VERSION`, default
`>=0.1.0`), `registry`, `authors`, `keywords`, `dependencies`
(`{name: range}`). Unknown fields are tolerated so newer manifests still
load; known fields are type-checked. Dependency objects are sorted on
save for stable diffs.

## Version ranges

`exact` (`1.2.3`, `=1.2.3`), `^1.2.3` (≥1.2.3 <2.0.0; `0.x`: <0.3.0 /
<0.0.4), `~1.2.3` (≥1.2.3 <1.3.0), `>=` `>` `<=` `<`, partial versions
(`1.2` → ≥1.2.0 <1.3.0, `1` → ≥1.0.0 <2.0.0), AND by space/comma, OR by
`||`, `*`/empty = any release. Prereleases only match when a comparator
names the same `X.Y.Z` base (or the version equals it).

## Resolution

* deterministic: package names processed alphabetically, versions tried
  newest-first, lockfile-pinned versions tried first;
* backtracking over version choices with a work cap (20000);
* conflicts report the package, the competing ranges and who required
  them; dependency cycles are rejected with the cycle path;
* each chosen version's `pooria` range is checked against the running
  compiler; incompatible versions are skipped (counted in the error);
* `pooria.lock` records, per package: name, exact version, source
  repository, artifact URL, SHA-256, the package's own dependency
  snapshot, plus the registry identity used for the resolution;
* with an unchanged lockfile, repeated installs resolve to the same
  versions and checksums (tested).

## Registry selection

`--registry` > `$POORIA_REGISTRY` > project `pooria.json` `registry` >
`$POORIA_HOME/config.json` `registry` > default
`https://raw.githubusercontent.com/xpoorib/pooria-packages/main`.

An explicit `--registry` passed to `install`/`remove`/`update` is
persisted into the project manifest so later runs are reproducible.

Registry documents: `index.json`, `packages/<name>/package.json`,
`packages/<name>/versions.json` — see docs/registry.md. The registry may
be a URL or a plain local directory (used by the test suite); `file://`
and local paths work with no network at all.

## Offline

`POORIA_OFFLINE=1` (or `"offline": true` in `config.json`) never touches
the network: metadata comes from the mirror, artifacts from the cache;
a missing cache entry is an error naming what to run once online. When
the registry is unreachable but a cached copy exists, commands fall back
to it with a warning on stderr.

## Module integration

A bare `use name.` first checks the standard library (unchanged
behaviour), then the project's installed packages: the importing file's
directory is walked up to the nearest `pooria.json`, the lockfile picks
the installed version, and `<pkg>/<main>` is loaded. Modules from
packages are referenced as `name.member`, e.g. `hello.greet(…)`.

Because manifest names may contain `-` (`hello-lib`) while a `use` name
must be an identifier, an import identifier containing `_` also resolves
to the hyphenated package: `use hello_lib.` loads the package
`hello-lib` (an exact name match always wins; `hello.lib` style names
should use `_` for `-`).

* not installed → compile error `unknown module 'hello' … run
  'por install hello'`;
* `use "./relative.pooria"` inside a package resolves relative to the
  package root;
* only what exists is claimed: there is no global (user-level) package
  visibility, no package scripts, and no auto-execution of package code
  at install time.

## Security summary

See docs/package-security.md. Highlights: every artifact is verified
against the lockfile/metadata SHA-256 (or the install is rejected);
archives are extracted with traversal/symlink/bomb protections; no
package code or hooks run during install; tokens are never printed and
never placed on command lines.

## Platform support

* **Linux: supported and tested** — the entire suite, including the
  end-to-end package tests, runs on Ubuntu in CI (plus a separate
  ASan/UBSan job) on every push and pull request.
* **Windows: supported and tested** (MSYS2 UCRT64, MinGW-w64 gcc) — the
  same four suites (language unit, package unit, integration, package
  E2E) run on `windows-latest` in CI and pass. What that means in
  practice:
  - the CRT differences are centralized in `src/portable.h` (one-arg
    `mkdir`, `lstat`→`stat` since installs never create symlinks,
    `PATH_MAX` fallback); subprocesses use `_spawnvp` (never a shell);
  - stdout/stderr are LF for pipes and files (deterministic output for
    tests and tooling); an interactive console keeps CRLF;
  - deep-nesting guards work because the Windows link reserves a 32 MB
    stack (spec §9 thresholds are unchanged);
  - `curl.exe` is used for http(s) fetches; CI exercises `file://`
    registries only, so remote fetches on Windows are implemented but
    not CI-proven;
  - **MSVC is not supported** — MinGW-w64/MSYS2 only.
* **macOS: expected to work** (POSIX code paths) but not CI-verified.

## Known limitations

* `.ppkg` archives are ZIP with **stored (uncompressed) entries only**;
  deflated archives are rejected with a clear message (see
  docs/package-format.md).
* `por publish --upload` requires the GitHub CLI (`gh`) and an
  authenticated session (`gh auth login`, `GH_TOKEN`, `GITHUB_TOKEN` or
  `POORIA_TOKEN`); publishing never happens implicitly.
* The default registry repository (`xpoorib/pooria-packages`) may not
  exist yet — point `--registry` at your own registry in the meantime
  (docs/registry.md).
