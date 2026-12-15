# Package security

This document states what the POORIA package manager actually does to
keep installs safe, and what it does **not** protect against. Claims
here are backed by code in `src/zip.c`, `src/registry.c`,
`src/pkgman.c`, `src/http.c` and by tests (`tests/pkg.c`,
`tests/package.sh`).

## Threat model

| Adversary | Goal |
| --- | --- |
| Malicious registry / MITM | Serve tampered artifacts or metadata |
| Malicious package | Escape the project directory, plant executables, run code at install time |
| Malicious archive | Path traversal, symlink escape, decompression bombs |
| Credential leak | Steal `GITHUB_TOKEN`/`POORIA_TOKEN` from commands or logs |
| Corrupted storage | Bit-rot in cache or project files going unnoticed |

## Guarantees

### 1. Integrity is never optional

* Every artifact download requires a SHA-256 from metadata; missing or
  malformed checksums are rejected **before** any network I/O
  (`reg_download`).
* The fetched bytes are hashed and compared; on mismatch the partial
  file is deleted and the install fails with
  `checksum mismatch … artifact rejected`.
* `pooria.lock` stores the checksum; cached artifacts are re-hashed on
  every install and on `por verify`, and a bad cache entry is dropped
  and re-fetched (still verified).
* `por verify` re-hashes every installed file against
  `.integrity.json`, cross-checks the embedded manifest against the
  lock, and flags **unexpected extra files** (detection of injected
  content).

### 2. No code executes on install

* Install/extract/verify never run package code, scripts, or hooks —
  there is no lifecycle-script mechanism at all.
* Extracted files are written mode `0644`; execute bits are stripped, so
  a package cannot plant an executable and rely on a later `./` run.
* Compilation happens only when *you* run `por run`/`por check`/
  `por publish` on code you opted into.

### 3. Archives are treated as hostile

See docs/package-format.md for the full list. In summary, extraction
rejects traversal (`..`), absolute paths, drive letters, backslashes,
symlinks, duplicate names, header swap attacks, encrypted or deflated
entries (v1), CRC mismatches, and entry/size/count bombs (1024 entries,
32 MiB/entry, 64 MiB total). Install extracts into a temporary directory
and renames only after full validation, so a failed install cannot leave
a half-package behind.

### 4. Credentials are never exposed

* The GitHub token (from `GH_TOKEN`, `GITHUB_TOKEN`, or
  `POORIA_TOKEN`) is passed to `curl` via an **anonymous config on
  stdin** (`curl -K -`) or set in a **forked child's environment** for
  `gh` — never as an argv element, never in a URL, never printed.
* Error messages contain URLs and file paths, not credentials.
* `por publish` without `--upload` performs no network writes at all;
  `--upload` requires an already-authenticated `gh` and fails loudly
  otherwise. Nothing publishes implicitly.
* Tests never require or embed a real token; the CI workflows declare
  only `contents: read` (release upload uses the ephemeral
  `github.token`, scoped to that one workflow).

### 5. Inputs are bounded

* JSON parsing is depth-limited and syntax-strict (`src/json.c`).
* Manifest/lock/registry fields are size- and shape-checked; package
  names, versions and ranges have explicit grammars.
* HTTP uses `--max-time`, `--connect-timeout`, `--max-filesize` plus a
  post-download size check; resolver work is capped (20 000 steps).

### 6. Filesystem containment

* Project writes stay under `<root>/.pooria/`, `pooria.lock`,
  `pooria.json` and `dist/`; user-level writes under `$POORIA_HOME`.
* No symlink following during package walks; symlinks in packages are
  refused outright (on disk and in archives).
* Temp names embed the PID; directories are created with explicit
  parents only.

## Residual risks (honest list)

* **Trust in the registry's metadata**: checksums protect against
  tampering *in transit and at rest*, but if an attacker controls the
  registry they can publish a *new* malicious version with a matching
  checksum. Pin versions/ranges and use `por verify` in CI.
* **No sandbox for code you run**: `por run` executes code with your
  user privileges — installing a package is safe, *running* its code is
  an explicit trust decision (the compiler never auto-runs packages).
* **`por publish --upload` trusts `gh`**: the GitHub CLI handles
  authentication; we invoke it without shell interpolation and without
  putting tokens on argv, but its own security model applies.
* **Windows: CI-verified on MSYS2/MinGW-w64** — the full package test
  suite (checksum verification, traversal/symlink rejection, offline
  mode, conflicts, tamper detection) runs green on `windows-latest`.
  Caveats: http(s) fetches go through `curl.exe` (not CI-exercised on
  Windows), and no MSVC-specific claims are made
  (docs/package-manager.md).
* **Deflated ZIP not supported (v1)**: rejected rather than parsed —
  a smaller parser surface, at the cost of compatibility.

## Phase 3 security review (2026-12-14, PR #12)

Re-review of every untrusted-input boundary, after the runtime audit:

| boundary | controls | fuzzed? |
|---|---|---|
| source text (lexer/parser/sema) | size capped by callers; nesting/limits per spec §9; error recovery bounded (≤10 errors) | **yes** (`lexer`, `parser`, `sema` targets) |
| `.pbc` bytecode | magic/version/length/CRC gates → structural + jump + stack-dataflow verifier; capture-count and init-upvalue rules added; frame stack bounded at `VM_STACK_MAX` | **yes** (`pbc` target, CRC rewritten per mutation so mutations reach the verifier) |
| JSON / manifest | depth/size limits in `json.c`; schema validation in `manifest_parse` | **yes** (`json`, `manifest`) |
| zip archives | central-directory parsing bounds; per-entry CRC; `zip_path_safe` rejects traversal/absolute/`..` names; no symlink creation; deflated entries rejected (smaller parser surface) | **partially** — read-only parsing + `zip_path_safe` fuzzed; **`zip_extract`-to-disk deliberately not fuzzed** (a traversal bug would damage the host *during* the run); covered by package-test negative batteries instead — explicitly incomplete |
| filesystem ops | normalized paths, package-root escape check for quoted imports (compile.c F-9), least-privilege temp usage | no (not fuzzed) |
| memory | exact GC accounting; bounded frames; bounded map probes; bounded fuzz inputs (8 KiB) + per-input 2 s alarm | enforced by harnesses |

**Residual risks (honest):**
* `zip_extract` end-to-end is not under fuzz (above) — mitigation is
  the read-only parse fuzzing + package-test extraction batteries.
* The VM executes verified-but-semantically-untrusted bytecode: verification
  bounds memory/stack/jumps but cannot prove program intent — `por run`
  is **not a security sandbox** (also stated in `package-manager.md` and
  `STATUS.md`).
* Fuzzing is smoke/differential grade (thousands of iterations per run,
  committed seeds); it is **not** coverage-guided proof and no coverage
  numbers are claimed.
* Registry trust and publish-authentication risks are unchanged from the
  sections above.

## Reporting

Please open a GitHub issue with the label `security` (or a private
advisory if the repository has them enabled) describing the affected
component, a reproduction, and impact. Do not attach real credentials
to any report.
