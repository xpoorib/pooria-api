# POORIA — Final Roadmap

> **HISTORICAL RECORD (PR #12 batch, 2026-12-14).** This is the phase
> tracker as it stood when the PR #12 engineering batch closed. Test
> counts and phase statuses below are snapshots of that date. **Current
> status lives in `docs/STATUS.md`**; the current repair register is
> `docs/REPAIR-2026-12-15.md`; the feature ladder is the root
> `ROADMAP.md`.

**Status board for the autonomous engineering mission.** Authoritative
phase tracker for that batch; supersedes `docs/ENGINEERING_ROADMAP.md`
(kept as the Phase 0–2 historical record).

Status vocabulary: `NOT STARTED` · `IN PROGRESS` · `BLOCKED` ·
`IMPLEMENTED` · `TESTED` · `PR OPEN` · `APPROVED` · `COMPLETED`.

Branching: work ships as sequential PRs from
`arena/e7904d41-pooria-language` (workspace constraint), one open PR
per phase batch, owner merges.

## Phase board

| # | Phase | Status | Notes / evidence |
|---|---|---|---|
| 0 | Full repository audit | **COMPLETED** | `docs/FINAL_ENGINEERING_AUDIT.md` (+ historical `ENGINEERING_AUDIT.md`) |
| 1 | Compiler & language core | **COMPLETED** | multi-error parse, recovery, diagnostics; hoisting + Any-arithmetic (PR #9); 51-probe battery |
| 2 | Type system | **COMPLETED** | spec §5 fully probed; **T-1 resolved** (literal element join, spec §5.2; rule-2 `Any` edge documented as bounded); enums/optional/ownership: not in 0.1 by spec (§10) |
| 3 | Runtime & VM | **COMPLETED (PR #12)** | full audit of vm/value/gc/verify/bc/format; **9 defects fixed** (GC never collected; map probe hangs; 5 malformed-bytecode/crash vectors incl. cyclic print SIGSEGV) each with regressions; ASan clean; fuzz feeders shipped (see Phase 9) |
| 4 | Standard library | **IN PROGRESS** | 6 modules shipped & spec-§12-tested (Math/Strings/Collections/IO/Files/Time); gaps: env vars, path helpers, text formatting, user-facing networking (§10-reserved), Date/time richer API |
| 5 | Developer experience | **IN PROGRESS** | shipped: `por fmt` (AST formatter, `#`-comments preserved, idempotent, `--check`) and `por test` (`*_test.pooria` runner, JSON output) — both tested in unit/integration suites; still exit-2 honest stubs: `lint/doc/clean/lsp/dbg`; formatter core = `src/fmt.c` (`format.c` is the pbc reader); REPL history = later |
| 6 | LSP & VS Code | **PARTIAL** | extension ✅ (own TS server: diagnostics/completion/hover/def/refs/symbols, 89 tests, CI); standalone `por lsp` missing; rename/code-actions/formatting via LSP = later |
| 7 | Debugger | **NOT STARTED** | needs VM debug hooks (break/step/inspect) + DAP adapter; `.pbc` line info exists; must not ship fake controls |
| 8 | Package manager | **MOSTLY COMPLETE** | manifest/semver/lockfile/SHA-256/offline/local+remote registries + security doc + 149/69 tests; remaining: dependency-conflict diagnostics polish, remote-registry policy (no public registry ops without approval) |
| 9 | Testing & security | **MOSTLY COMPLETE (PR #12)** | 453+149+41+69+10 checks; ASan/UBSan CI; negative pbc/zip/json batteries; **fuzzing shipped**: 7 targets (lexer/parser/sema/pbc/json/zip/manifest) + committed corpus + repro docs + `make fuzz-smoke` + libFuzzer CI job — smoke/differential only, no coverage claims; remaining: static analysis pass, `zip_extract`-to-disk fuzzing (documented gap) |
| 10 | Cross-platform | **MOSTLY COMPLETE (PR #12)** | Linux (gcc **+ Clang**) + Windows MSYS2 CI green; **macOS job added** (claims only while green); MSVC unsupported (documented) |
| 11 | Documentation | **PARTIAL** | spec/architecture/pkg docs strong; missing: installation, getting started, CLI reference, changelog, troubleshooting, language comparison; all doc examples must run through the examples gate |
| 12 | Self-hosting | **NOT STARTED** | evaluate expressiveness first; staged bootstrap (C11 stage-0 → POORIA compiler → stage-2); blockers to be listed honestly, no claims before reproducible success |
| 13 | Release engineering | **PARTIAL** | `release.yml` workflow exists; missing: CHANGELOG, versioning/migration policy doc, install instructions, reproducible-build notes; **no stable 1.0 until quality bar met** |
| L | GitHub Linguist recognition | **BLOCKED (upstream policy)** | grammar + entry + samples prepared; **≥2000 files/yr usage requirement not met** (26 files, 1 repo) — PR deliberately held; see `GITHUB_LINGUIST_SUPPORT.md` |
| R | Final project report | **IN PROGRESS** | `docs/FINAL_PROJECT_REPORT.md` written for this phase batch (mission §12) |

## Execution order (mission §18, adjusted for dependencies)

1. ~~Audit~~ → 2. critical bugs (done through Phase 2) →
3. runtime hardening (Phase 3 remainder = fuzz feeders) →
4. stdlib gaps (Phase 4) → 5. CLI + formatter + linter + `por test`
(Phase 5; unblocks docs examples) → 6. standalone LSP polish
(Phase 6) → 7. debugger feasibility spike (Phase 7) → 8. pkg polish
(Phase 8) → 9. fuzzing + CI expansion (Phase 9/10 in parallel:
macOS/clang jobs) → 10. docs set (Phase 11) → 11. self-hosting
evaluation (Phase 12) → 12. Linguist re-check when usage qualifies
(Phase L) → 13. release engineering (Phase 13) → final report (R).

## Decision register (owner)

- **T-1 (CLOSED 2026-12-14):** Option A adopted (literal element
  join, spec §5.2); rule-2 `Any` element flow kept and documented
  (stdlib `List[Any]` polymorphism depends on it); B/C remain future
  options — `DESIGN-generics.md` §3/§7.
- Public registry publishing, releases, breaking spec changes:
  approval required each time (mission rules).
