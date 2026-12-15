# POORIA — Final Project Report (Phase 3 batch, PR #12)

> **HISTORICAL RECORD (2026-12-14).** Report for the PR #12 batch; test
> counts and claims are that session's. Current status: `docs/STATUS.md`;
> current repair register: `docs/REPAIR-2026-12-15.md`.

**Date:** 2026-12-14 · **Branch:** `arena/e7904d41-pooria-language` ·
**Mission:** Phase 3 (Runtime & VM) + fuzzing + CI stabilization +
documentation consistency (master prompt §1–§12).

This report answers the twelve required questions with evidence. Every
claim below was produced by a command run in this session; nothing is
inferred from intent.

---

## 1. Starting commit SHA

`f1cb2b1` — *Merge pull request #11* (main at mission start; PR #11 had
just merged the T-1 type-soundness fix).

## 2. Final commit SHA

The PR head at publication — see PR #12 (this file is committed as part
of that PR; `git log origin/arena/e7904d41-pooria-language` is the
authoritative list). Batch commits:

| SHA (short) | content |
|---|---|
| `8d88de4` | runtime audit fixes (G-1..V-5) + 22 regression checks |
| `ce64dad` | fuzzing infrastructure (7 targets, driver, corpora, docs) |
| `5bc64c4` | CI: Clang + libFuzzer + macOS jobs |
| `8550e23` | fuzz build failures surfaced as check annotations |
| `cc697ac` | generate `src/stdlib_gen.c` before libFuzzer builds |
| `1832d58` | ship `.pbc` seed corpus, pre-create `fuzz/crashes/` |
| `18f73d7` | GC temp roots (3 defects) + `POR_GC_STRESS` + docs pass |

## 3. Runtime defects discovered

Nine from the audit, three more from the GC stress mode (R-10..R-12):

| ID | defect | class |
|---|---|---|
| R-1 | GC mark walked the global object list → **collector never freed anything** (30M-alloc program OOM'd under 400 MB) | memory / long-running |
| R-2 | sweep subtracted `sizeof(Obj)+64` instead of the real size → would disable future collections | memory accounting |
| R-3 | map insert/get/delete probed until an empty slot → **infinite loop** on a tombstone-filled table | hang |
| R-4 | `str_concat` int-length overflow → negative allocation size | size arithmetic |
| R-5 | `MAKE_CLOSURE` capture count unchecked against child `n_upvals` → OOB `cells[]` read from crafted `.pbc` | bytecode safety |
| R-6 | init protos with upvalues → OOB read in `run_init` | bytecode safety |
| R-7 | `setup_frame` unbounded stack growth → multi-GB request from nested 65535-local frames | resource exhaustion |
| R-8 | interpreter `ip` check missed negative offsets | defense in depth |
| R-9 | `print` of a self-containing list → **SIGSEGV** (unbounded recursion in `value_to_text`) | crash on valid source |
| R-10 | `vm_create`: ModuleObj unrooted while its name/prelude allocate → collected mid-construction (stress mode) | GC rooting |
| R-11 | `vm_raise_msg`: message/kind strings unrooted across `error_new` (stress mode) | GC rooting |
| R-12 | `OP_RAISE`: kind string unrooted across `error_new` (stress mode) | GC rooting |

## 4. Runtime defects fixed

**All twelve.** Each has a regression: R-1/R-2 by the 30M-alloc long-run
probe + exact-accounting assertions in `tests/unit.c`; R-3 by a direct
tombstone-table unit test (previously hung); R-5/R-6 by hand-built
images that `pbc_load` must reject with the right message; R-7 by a
frame-stack-bomb image that must raise a graceful fault (not OOM/SEGV);
R-9 by an integration test (bounded output, exit 0); R-10..R-12 by the
`POR_GC_STRESS` integration test (identical output in both modes) which
is also executed under ASan in `make test-asan`.

## 5. GC and VM improvements

- **Marking:** recursive/global-chain walk → iterative gray-stack DFS
  (cycle-safe, C-stack-bounded for arbitrarily deep structures).
- **Accounting:** exact per-object sizes; `bytes_alloc`/`next_gc`
  remain meaningful over long runs.
- **Rooting:** explicit `tmp_roots[8]` slots for C-local objects that
  live across another allocation (same pattern the stdlib natives
  already used); marked in `mark_roots`.
- **Verification harness:** `POR_GC_STRESS=1` collects before every
  allocation — any future rooting mistake becomes an immediate,
  ASan-visible use-after-free in the integration suite.
- **VM bounds:** frame reservation capped at `VM_STACK_MAX` with a
  graceful fault; `ip` validated on both ends; closure capture counts
  validated at build and load time.
- **Printing:** depth-limited (64) so cyclic/pathological values print
  a bounded representation instead of crashing.

## 6. Fuzz targets implemented

Seven, all real, all executed:

`lexer`, `parser`, `sema` (full front end), `pbc` (deserializer +
verifier, with per-mutation CRC rewriting so mutations reach the
parser), `json`, `zip` (read-only entry parsing + `zip_path_safe`),
`manifest`.

Infrastructure: deterministic xorshift driver (same seed = same
sequence), committed seed corpora, 8 KiB input cap, per-input 2 s
alarm, address-space rlimit (skipped under ASan), crash archiving to
`fuzz/crashes/` with exact reproduction commands, `make fuzz-smoke` in
`make test` (POSIX), ASan variant in `make test-asan`, and a Clang
libFuzzer CI job (20k runs per target). `fuzz/README.md` records scope
honestly: **smoke/differential grade, no coverage claims**;
`zip_extract`-to-disk is explicitly not fuzzed, with the reason.

Executed validation: smoke 7×3000 on the default seed in every `make
test`; 7×6000 × seeds {1, 42, 987654321} under ASan/UBSan (126k
executions, 0 findings); CI libFuzzer job green.

## 7. Security findings

- **Fixed:** the twelve defects above — of which R-5/R-6/R-7 are
  crafted-bytecode exploitation primitives (OOB read, memory
  exhaustion), R-3 a remote-ish hang (any package containing the
  workload), R-9/R-10..R-12 crash/corruption vectors on valid inputs.
- **Verified unchanged:** zip-slip/traversal rejection, JSON depth
  limits, `.pbc` magic/version/length/CRC gates, package SHA-256
  verification, no secrets in the repo, workflows at
  `permissions: contents: read`, tests need no tokens.
- **New documentation:** `docs/package-security.md` §"Phase 3 security
  review" — per-boundary control/fuzz table and residual risks.
- **Residual risks (honest):** `zip_extract`-to-disk not fuzzed
  (mitigated by read-only parse fuzzing + package-test extraction
  batteries); `por run` executes code and is **not a security sandbox**;
  fuzzing is not coverage-guided proof; registry/publish trust model
  unchanged from the doc's original sections.

## 8. Test results with exact counts

All run in this session (`make` first, gcc 12.2, `-O2`):

| command | result |
|---|---|
| `make` | **0 warnings** |
| `make test` | unit **453/0**, pkg **149/0**, integration **41/41**, package **69/69**, examples **10/10**, fuzz-smoke **7/7** |
| `make test-asan` | same counts, **0 ASan/UBSan/leak findings** (includes ASan fuzz smoke + GC-stress test) |
| fuzz deep run | 7 targets × 6000 iters × 3 seeds under ASan/UBSan = **126k executions, 0 findings** |
| `cd vscode && npm test` | **89 passing** (CI job) |
| CLI honesty check | `por fmt/lint/test/doc/clean/lsp/dbg` all exit **2** with ROADMAP pointer (verified) |

## 9. CI status and workflow links

Workflow: `.github/workflows/ci.yml` — 7 jobs, no job disabled, no
`continue-on-error`.

Validating run for the batch (commit `1832d58`, all 7 green):
**run `49370853311`** — https://github.com/xpoorib/pooria-language/actions/runs/49370853311

| job | result |
|---|---|
| build + test (Ubuntu) | pass |
| build + test (Ubuntu, Clang) | pass |
| ASan/UBSan + leak detection | pass |
| build + test (Windows, MSYS2 UCRT64) | pass |
| **build + test (macOS)** | pass |
| **libFuzzer smoke (Clang, ASan/UBSan)** | pass |
| VS Code extension | pass |

(A subsequent run validates the final GC-rooting commit `18f73d7`; see
PR #12 checks for its status.) MSVC: not claimed. macOS: claimed only
while the macOS job stays green.

**Also fixed:** `.github/workflows/package-validation.yml` had failed on
*every* run since it existed — its manifest glob also matched
`vscode/snippets/pooria.json` (a VS Code snippet collection) and ran
`por validate` on it. The step is now scoped to package
manifests/lockfiles under `vscode/` exclusion; the strict validation
itself is unchanged, and the failure was reproduced locally before and
after the fix.

## 10. Documentation files updated

- **created** `docs/STATUS.md` — single authoritative status summary
  (feature matrix, exact counts, limitations, reproduction commands);
  explicitly marks `ENGINEERING_AUDIT`/`ENGINEERING_ROADMAP` as
  **historical** (banners added).
- **created** `docs/FINAL_PROJECT_REPORT.md` (this file).
- `README.md` — test counts row (453/149/41/69/10 + fuzz smoke).
- `ROADMAP.md` — counts + CI row (gcc/Clang/macOS/libFuzzer).
- `docs/FINAL_ROADMAP.md` — Phase 3 COMPLETED; Phases 5/9/10 rows
  updated to actuals; report row set.
- `docs/FINAL_ENGINEERING_AUDIT.md` — R-1..R-12 findings block; O-3/O-4
  resolved; component rows (GC repaired, fuzzing shipped, 7-job CI);
  evidence table updated to executed numbers.
- `docs/package-security.md` — Phase 3 security review + residual risks.
- `docs/GITHUB_LINGUIST_SUPPORT.md` — unchanged this batch (blocker
  still valid; see it for Linguist status).
- `spec/POORIA.md` — documents the depth-64 formatting bound (behavior
  note; no semantic change).

## 11. Remaining blockers

- **Linguist recognition:** upstream requires ≥2000 indexed files per
  extension per year (excluding forks); POORIA has ~0 in the wild.
  Grammar/entry/samples are prepared — blocked on usage, documented,
  no PR filed (`docs/GITHUB_LINGUIST_SUPPORT.md`).
- **No clang locally** (sandbox): libFuzzer runs only in CI — validated
  there, not here.
- **Job-log retrieval** from this sandbox is blocked (blob-storage
  host) — failures are surfaced via `::error::` annotations instead.
- **`zip_extract`-to-disk fuzzing** deliberately omitted (documented).
- Phase 5 DX work (formatter/linter/`por test`), standalone LSP,
  debugger, docs set, self-hosting assessment, release engineering —
  queued per `docs/FINAL_ROADMAP.md`.

## 12. Next recommended phase

**Phase 5 — Developer experience** (per the roadmap's dependency
order): formatter core (real, deterministic, check-mode), linter, native
`por test` runner — turning the verified exit-2 stubs into honest
implementations, then the documentation set (installation, CLI
reference, changelog, troubleshooting) that depends on them.
