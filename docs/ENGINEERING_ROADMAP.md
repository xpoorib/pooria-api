# POORIA — 12-Phase Engineering Mission Roadmap

> **HISTORICAL RECORD.** This document captures the Phase 0–2
> era of the engineering roadmap (dated snapshots of test counts and
> findings). It is kept for provenance. **Current status lives in
> `docs/STATUS.md`**; the phase tracker is `docs/FINAL_ROADMAP.md`;
> the consolidated findings register is `docs/FINAL_ENGINEERING_AUDIT.md`.


Execution tracker for the production-quality engineering mission. This is
the **phase status board**; `ROADMAP.md` (repository root) remains the
feature/versions roadmap and `spec/POORIA.md` the language definition.

Status vocabulary: `NOT STARTED` · `IN PROGRESS` · `BLOCKED` ·
`IMPLEMENTED` · `TESTED` · `PR OPEN` · `APPROVED` · `COMPLETED`.
A phase is `COMPLETED` only after its PR is merged.

## Branching note

The mission suggests one branch per phase (`phase-01-quality`, …). This
workspace can only operate on the session branch
`arena/e7904d41-pooria-language`, so phases are delivered as sequential
PRs **from that branch** — one open PR per phase, titled with the phase
name. PRs are never merged by the engineer; the owner merges.

## Phase status

| Phase | Scope | Status | Notes |
|---|---|---|---|
| 0 | Baseline audit | **COMPLETED** | `docs/ENGINEERING_AUDIT.md` §Phase 0; merged as PR #7 |
| 1 | Quality gates & correctness | **PR OPEN** | PR #8; H-1..H-4 + M-1, M-2, M-7 fixed; see audit §Phase 1 |
| 2 | Type system audit + generics design | **PR OPEN** | PR #9 (CI 4/4 green); T-2 hoisting + T-3 Any-arithmetic fixed; T-1 in `docs/DESIGN-generics.md` awaiting approval; see audit §Phase 2 |
| 3 | Compiler backend & bytecode | NOT STARTED | IR/codegen/verification/versioning audit |
| 4 | `por fmt` formatter | NOT STARTED | golden tests + idempotence required |
| 5 | LSP + VS Code | NOT STARTED | reuse compiler; no second parser |
| 6 | DAP debugger | NOT STARTED | real debugging only; no fake controls |
| 7 | `por test` runner | NOT STARTED | |
| 8 | Stdlib gaps, security, fuzzing | NOT STARTED | seeds + docs; no sanitizer suppression |
| 9 | Cross-platform (macOS, clang, coverage) | NOT STARTED | claim only what CI proves |
| 10 | Package manager & registry | NOT STARTED | no public registry ops without approval |
| 11 | Documentation & developer experience | NOT STARTED | all doc examples tested automatically |
| 12 | Self-hosting bootstrap | NOT STARTED | stages 0-4; claim only after reproducible success |

## Phase 2 record

- **Objective:** type-system correctness audit (checking, scope,
  inference, diagnostics, safety) + versioned generics design.
- **Fixed:** T-2 mutual recursion (top-level signature hoisting,
  spec §4.2), T-3 `Any` arithmetic/comparison (spec §5.3, with
  `OP_TONUM` materialization).
- **Proposed (breaking, awaiting approval):** T-1 list-literal/variance
  soundness — `docs/DESIGN-generics.md` (options A/B/C).
- **Tests:** unit 425/0 (+4), integration 38/38 (+2), ASan clean;
  51-probe battery classified (46 match, 4 probe-expectation errors,
  1 pending-approval finding).
- **Changed files:** `src/sema.c`, `src/codegen.c`, `spec/POORIA.md`,
  `tests/unit.c`, `tests/integration.sh`, `docs/DESIGN-generics.md`
  (new), `docs/ENGINEERING_AUDIT.md`.
- **Known limitations:** variable initialization order (no global
  hoisting); spec-legal `Any` covariance caveat documented.
- **Remaining:** PR review/merge; T-1 decision; Phase 3 next.

## Phase 1 record

- **Objective:** resolve all verified Phase 0 findings.
- **Fixed:** H-1 (README snippet), H-2 (`examples/fizzbuzz.pooria`),
  H-3 (spec §6 vs §11 grammar contradiction — §11 now matches the
  implemented chain form; §6 documents newline absorption), H-4
  (package-validation build step), M-1 (examples+README gate),
  M-2 (VS Code test job + generated-stdlib sync check), M-7 (REPL
  session growth: per-round source release + round arena).
- **Tests:** `make` 0 warnings; `make test` = unit 421/0 (195 new
  checks), pkg 149/0, integration 36/36, package 69/69, examples 8/8;
  `make test-asan` all green, 0 findings; `vscode` 89/89; REPL smoke
  (1000 rounds, multiline, post-reclamation arity diagnostic).
- **Changed files:** `src/compile.{c,h}`, `src/sema.c`, `src/repl.c`,
  `tests/unit.c`, `tests/examples.sh` (new), `Makefile`,
  `README.md`, `examples/fizzbuzz.pooria`, `spec/POORIA.md`,
  `.github/workflows/{ci,package-validation}.yml`.
- **Known limitations:** failed-sema rounds still leave small persistent
  arena garbage (rolled-back symbols); documented in the audit.
- **Remaining:** PR review/merge, then Phase 2.
