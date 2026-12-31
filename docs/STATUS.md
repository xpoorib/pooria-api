# POORIA — Authoritative Status

**This file is the single source of truth for project status.** Other
documents are scoped as follows:

| document | role |
|---|---|
| **`docs/STATUS.md` (this file)** | current status, exact test counts, feature matrix |
| `docs/FINAL_ROADMAP.md` | phase tracker (plan + per-phase evidence; dated PR #12 batch — see `docs/REPAIR-2026-12-15.md` for the current audit-fix register) |
| `docs/FINAL_ENGINEERING_AUDIT.md` | consolidated findings register (dated PR #12 batch — historical findings register) |
| `docs/REPAIR-2026-12-15.md` | current repair/hardening register (this pass: GC-rooting fix, hostile-archive tests, sandboxed zip fuzz target, docs/SECURITY/licensing) |
| `SECURITY.md` (root) | vulnerability reporting policy (private GitHub advisory channel) |
| `docs/GETTING-STARTED.md` | tested install → first program → project → tests → packages walkthrough |
| `docs/SELF-HOSTING-ASSESSMENT.md` | evidence-based Stage 2 readiness (NOT STARTED; blockers + staged exits) |
| `LICENSING.md` (root) | fact record: repository has no project license yet; third-party licenses listed |
| `docs/GITHUB_LINGUIST_SUPPORT.md` | Linguist upstream status + blocker |
| `docs/ENGINEERING_AUDIT.md`, `docs/ENGINEERING_ROADMAP.md` | **HISTORICAL** — Phase 0–2 records, kept for provenance; their test counts are dated snapshots, not current |
| `ROADMAP.md` (root) | feature/version ladder (user-facing) |
| `spec/POORIA.md` | language definition (what the implementation must do) |

Last updated: **2026-12-15**, branch `arena/d3c2fdeb-pooria-ecosystem`
(ecosystem expansion: native extension layer, ecosystem stdlib modules,
application framework, SDK commands).

## Test results (exact, from executed runs)

| suite | result | command |
|---|---|---|
| language unit | **496 / 0 failures** | `make test` → `./tests/unit` |
| package unit | **195 / 0 failures** | `./tests/pkg` |
| integration | **52 / 52** | `bash tests/integration.sh` |
| package-manager E2E | **69 / 69** | `bash tests/package.sh` |
| examples gate | **12 / 12** | `bash tests/examples.sh` |
| ecosystem stdlib/framework/SDK | **36 / 36** | `bash tests/stdlib.sh` |
| language API (api/) | **129 / 129** | `bash tests/api.sh` |
| native `por test` suites | **5 files / 0 failed** | `por test tests` (crypto, database, framework, pooriadb, system_async) |
| PooriaDB guards | **passed** (engine SQLite-free, backend registered, suite green) | `bash tests/pooriadb.sh` |
| fuzz smoke | **8 targets × 3000 iters** (default seed) | `make fuzz-smoke` (in `make test`, POSIX) |
| ASan/UBSan + leaks | **0 findings** over all of the above + ASan fuzz smoke | `make test-asan` |
| VS Code extension | **89 passing** | `cd vscode && npm test` |

Fuzz validation beyond smoke (2026-12-14, 7-target era): 7 targets ×
6000 iters × seeds {1, 42, 987654321} under ASan/UBSan = **126k
executions, 0 findings**. The `zipextract` target was added 2026-12-15
(sandboxed extraction to disk) and is covered by the smoke run and the
libFuzzer job, not by that historical 126k run.

**GC stress mode:** `POR_GC_STRESS=1` makes the collector run before
*every* allocation; the integration suite runs a closures/records/maps/
errors program in both modes and requires identical output. This found
(and now guards) three real root-tracking defects (unrooted module
objects, message/kind strings, raise paths). 2026-12-15: the same mode
found a fourth — `Database` row Maps built a column value in a C local
before allocating the key string, so under stress the freed value was
reused for the key and the row's value became the column name
(`db_ext.c` `row_to_map`, fixed; the whole native test suite now runs
under `POR_GC_STRESS=1` inside `tests/stdlib.sh`).

## Feature matrix (implemented · tested · partial · stub · blocked · missing)

| area | status | evidence / note |
|---|---|---|
| front end (lex/parse/sema, recovery, diagnostics) | **tested** | 453 unit checks; 51-probe type battery; hoisting (spec §4.2) |
| type system incl. T-1 literal join | **tested** | spec §5.2 join rule; rule-2 `Any` edge documented as bounded (`DESIGN-generics.md`) |
| bytecode verifier | **tested** | structural + jump + stack dataflow; 3 new rules (capture count, init upvalues, frame bounds); negative `.pbc` battery + fuzz `pbc` target |
| VM execution | **tested** | overflow/div-zero/bounds/stack faults graceful; cycle-safe printing (depth 64) |
| garbage collector | **tested** | **fixed 2026-12-14**: previously never freed (G-1); now iterative mark + exact accounting; long-run probe 30M allocs under 400 MB passes |
| stdlib core (Math/Strings/Collections/IO/Files/Time) | **tested** | spec §12 tests; `lib/*.pooria` |
| ecosystem stdlib (Crypto/JSON/Database/PooriaDB/Network/Web/System/Async/UI) | **tested** | `lib/*.pooria` + `ext/*.c`; 36 ecosystem checks + 5 `por test` suites; docs/STDLIB.md, docs/POORIADB.md |
| PooriaDB engine (`vendor/pooriadb` + `ext/pooriadb_ext.c`) | **tested** | vendored engine (pinned `d0640e6`, one local schema.c fix), handle slot 22 + shutdown closer, `fault`/`db` kinds, BUSY/reopen/rollback/pk regressions; ASan clean; CI `pooriadb-opt-out` job |
| native extension layer (`ext/pooria.h`) | **tested** | handle table, GC rooting, arg validation, error throwing, suspension hook; ASan/UBSan clean |
| app framework (`lib/App.pooria`) | **tested** | router/controllers/middleware/validation/sessions/auth/ORM/migrations; docs/FRAMEWORK.md; **library-level, not a compiler dependency** |
| SQLite backend (`vendor/sqlite` 3.55.0) | **tested** | prepared statements, transactions, migrations, introspection |
| Mbed TLS backend (`vendor/mbedtls` 3.6.2) | **tested** | hashes/HMAC/PBKDF2/AES-GCM/ChaCha20/CSPRNG/tokens; TLS client verify on by default |
| async runtime | **tested** | cooperative tasks/channels/timers, cancellation; **not parallel threads** (documented) |
| UI toolkit | **partial** | full widget tree + terminal renderer; **no windowed/graphical backend** |
| package manager | **mostly complete** | manifest/semver/lockfile/SHA-256/offline/local+remote registries; 195+69 tests; remote-registry policy = approval-gated |
| `por` CLI: run/check/build/dis/repl/version/help/pkg | **tested** | integration + package suites |
| `por test` | **tested** | recursive `*_test.pooria` and legacy `*_test.por` discovery, per-file pass/fail with stage + timing, `--json`, `--verbose`; exit 0/1/2; integration suite |
| `por fmt` | **tested** | AST printer, `#`-comments preserved, idempotent (`--check` = exit 1), syntax errors refuse (exit 2, file untouched); unit + integration suites |
| `por lint` | **tested** | style checks over `lib/` + `src/`; clean on the repo |
| `por doc/docs` | **tested** | doc-comment extraction to Markdown/JSON |
| `por clean` | **tested** | removes build artifacts (`--dist` also `dist/`) |
| `por dev` / `por serve` / `por doctor` / `por db` | **tested** | run project entry (+`--watch`), static HTTP server, capability check, SQLite CLI |
| `por lsp` / `por dbg` | **stub (honest)** | exit 2 + ROADMAP pointer; **not functional** |
| VS Code extension | **tested** | own TS server, 89 tests, CI job |
| standalone `por lsp` | **missing** | must not fork a second LS implementation (§10) |
| debugger / DAP | **missing** | no claims until it works on real programs |
| fuzzing | **tested (smoke)** | 8 targets, corpus, repro docs — *smoke/differential, no coverage claims*; `zip_extract`-to-disk is fuzzed inside a disposable sandbox (`zipextract` target), with the deterministic hostile-archive battery in `tests/pkg.c` as the property gate |
| CI: Ubuntu gcc, ASan, Windows MSYS2, VS Code, **Clang, libFuzzer, macOS** | **tested** | `.github/workflows/ci.yml` (7 jobs); MSVC unsupported (documented); macOS claims only if job green |
| GitHub Linguist | **blocked (upstream policy)** | ≥2000 files/yr usage rule; actual POORIA files ≈ 0 — `GITHUB_LINGUIST_SUPPORT.md` |
| self-hosting | **not started (assessment done)** | `docs/SELF-HOSTING-ASSESSMENT.md` |
| release engineering | **partial** | `release.yml` exists; CHANGELOG, install (`GETTING-STARTED.md`), versioning docs present; no tagged release published (needs owner authorization) |

## Known limitations (honest list)

- `zip_extract`-to-disk is fuzzed in a disposable sandbox (`zipextract`
  target) — that catches crashes/hangs, not path escapes. The escape
  property is gated by the hostile-archive regression battery in
  `tests/pkg.c` (`test_zip_hostile`). Explicitly incomplete as a proof.
- `por lsp` and `por dbg` remain stubs (exit 2). `por lint`, `por doc(s)`,
  `por clean`, `por dev`, `por serve`, `por doctor`, `por db` are
  implemented and tested.
- Ecosystem limits: sessions/rate-limits are in-memory per process; the
  ORM is a thin model helper (no relations/query builder); only SQLite is
  implemented (backend vtable ready for others); the HTTP server is
  single-threaded; the UI backend is terminal-only; async is cooperative
  on one thread. See docs/FRAMEWORK.md, docs/STDLIB.md,
  docs/ECOSYSTEM-SECURITY.md.
- No coverage measurement exists; none is claimed.
- GCC `-Wformat-truncation` false positive on the null-format-string
  guards was cleared (ternary form); the `-O1` ASan/UBSan build is now
  warning-free as well as the `-O2` default build.
- macOS: claims allowed only while the macOS CI job is green.

## Reproducing everything

```sh
make && make test          # all suites + fuzz smoke
make test-asan             # sanitizer pass over everything
cd vscode && npm test      # extension
bash fuzz/libfuzzer.sh     # libFuzzer pass (needs clang)
```
