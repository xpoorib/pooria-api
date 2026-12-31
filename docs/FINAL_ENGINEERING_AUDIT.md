# POORIA — Final Engineering Audit

> **HISTORICAL RECORD (PR #12 batch, 2026-12-14).** Findings register
> for that batch; superseded by `docs/REPAIR-2026-12-15.md` (current
> fixes) and `docs/STATUS.md` (current authoritative status). Counts
> quoted here are the 2026-12-14 runs.

**Status:** consolidated audit for that batch · **Date:** 2026-12-14 ·
**Updated:** PR #12 (Phase 3 runtime audit + fuzzing + CI) — current
numbers live in `docs/STATUS.md`; this file is the findings register ·
**Method:** fresh inspection of source, spec, docs, tests and CI at
`443f39d` (post Phase 1–2), cross-checked against the executed evidence
in `docs/ENGINEERING_AUDIT.md` (historical sections F-1..F-9, P/T/S/D/W
addenda, Phases 0–2). Every finding below was verified in this session
by reading the cited code or by running the cited command.

Scale: ~15.2k lines C11 (`src/`), ~2.3k lines of tests (`tests/`),
64 commits, 9 merged PRs, 4 CI workflows (5 jobs).

---

## 1. Architecture (as implemented)

```
source → lexer (327) → parser (816, error recovery ≤10 errors)
      → sema (1311, hoisted top-level signatures, spec §4.2/§5.3)
      → lower (147) → codegen (566) → Image (bytecode + const pool)
      → verify (430, structural + stack/type effects) → pbc serialize
      → VM (1041, tagged values) ⇄ GC mark-sweep (116)
```

- **CompileSession** owns a persistent arena, a **per-round arena**
  (REPL reclaims sources/AST each snippet — Phase 1 M-7), module table
  and one shared `Image`.
- **REPL**: one session/VM for the whole conversation; declarations
  persist; bounded per-round growth (unit-tested invariant:
  `sources.len==0`, `a_round.head==NULL`).
- **Package manager** (`pkgman` 1120 + manifest/lockfile/zip/registry/
  resolver/http): manifest + semver ranges + lockfile + SHA-256 +
  offline cache + local/remote registries; `docs/package-security.md`
  documents the threat model (zip-slip, traversal, checksums).
- **VS Code extension** (`vscode/`): real architecture —
  `client/` + `server/` (own TypeScript LSP: diagnostics, completion,
  hover, definition, references, symbols, snippets) + `shared/`
  bridging to the **real `por` CLI** for compiler diagnostics
  (`por check`), plus a structural analyzer for navigation.
  89 tests, own CI job incl. generated-stdlib sync check.

## 2. Component status

| Component | Status | Evidence |
|---|---|---|
| Lexer/parser/AST | **implemented** | unit battery; multi-error recovery (spec §9); examples gate |
| Semantic analysis | **implemented** | 453 unit checks; hoisting (PR #9); 51-probe type battery (Phase 2); T-1 literal join (PR #11) |
| Type system | **implemented, spec-aligned** | §5 matrix probed; **T-1 resolved** (literal element join, spec §5.2) — rule-2 `Any` edge documented as bounded (`DESIGN-generics.md`) |
| Bytecode + verifier | **implemented** | pbc round-trip + negative battery (bad magic/version/length/checksum/truncation) |
| VM + runtime errors | **implemented** | overflow/div-zero/stack-limit/bounds faults verified (spec §9) |
| GC | **implemented, repaired (PR #12)** | audit found the mark walk freed **nothing** (G-1: any root marked every object via the global `->next` chain) — fixed with iterative gray-stack marking + exact size accounting; 30M-alloc long-run probe + ASan green |
| Stdlib (6 modules) | **implemented** | Math/Strings/Collections/IO/Files/Time embedded from `lib/*.pooria`; spec §12 edge semantics tested |
| Modules/imports | **implemented** | qualified access, cycle detection, dependency-first init, quoted-path imports |
| Package manager | **implemented** | 149 unit + 69 E2E checks; security doc; local+remote registry support |
| CLI | **partial (honest)** | run/build/check/dis/repl/version + 10 pkg commands ✅; **all** of `fmt`/`lint`/`test`/`doc`/`clean`/`lsp`/`dbg` are verified exit-2 stubs (`lint`/`doc`/`clean` misleading fall-through fixed in PR #11); real implementations = Phase 5 |
| REPL | **implemented** | multiline, recovery, bounded growth; history/readline absent (documented) |
| VS Code extension | **implemented** | 89 tests + CI; no debugger integration |
| LSP standalone (`por lsp`) | **stub** | extension has its own TS server; no compiler-side LSP binary |
| Formatter (`por fmt`) | **stub** | no formatter core exists (`src/format.c` is the **.pbc reader**, despite its name) |
| Test runner (`por test`) | **stub** | golden/integration tests exist in shell; no user-facing runner |
| Linter | **missing** | not even dispatched by the CLI |
| Debugger | **stub** | no DAP, no VM debug hooks; line info exists in `.pbc` |
| Fuzzing | **implemented (PR #12), smoke-grade** | 7 targets (lexer/parser/sema/pbc+verifier/json/zip/manifest), committed corpus, deterministic repro driver, `make fuzz-smoke` in `make test`, libFuzzer CI job; **no coverage claims**; `zip_extract`-to-disk explicitly not fuzzed (documented) |
| CI | **implemented (7 jobs)** | Ubuntu gcc, Ubuntu **Clang**, ASan/UBSan, Windows MSYS2, **libFuzzer**, **macOS**, VS Code — see `docs/STATUS.md` for the validating run |
| Cross-platform | **mostly complete** | Linux (gcc + Clang) and Windows proven in CI; **macOS job added (PR #12)** — claims only while green; MSVC unsupported (documented) |
| Docs | **partial** | spec/architecture/pkg docs strong; missing installation guide, tutorial, CLI reference, changelog, troubleshooting, language comparison; **3 stale claims fixed this PR** (§3) |
| Examples | **implemented** | 3 examples + README snippet gated in `make test`/CI |
| Benchmarks | **implemented** | `make bench`, 9 cases, honesty rules in `bench/README.md` |

## 3. Findings (this audit)

### Fixed in this PR (doc-vs-reality)
| ID | Finding |
|---|---|
| F-1 | `README.md` feature table claimed "LSP, VS Code extension ❌ not yet" — the extension **ships** (89 tests, CI). Row split: extension ✅, standalone LSP/debugger/networking ❌ |
| F-2 | `README.md` test-count row stale (226/36) — actual 425 unit + 149 pkg + 38 integration + 69 E2E + 8 examples |
| F-3 | `spec/POORIA.md` §10 listed **"a package manager"** as reserved — it shipped (PR #4 era, README ✅ row). Removed from the reserved list; `fmt`/`test`/debugger/LSP remain reserved (still true) |
| F-4 | `ROADMAP.md` said "VS Code extension: planned" and "language server: planned" — extension shipped; accurate status recorded (embedded TS server works; standalone `por lsp` planned) |
| F-5 | TextMate grammar lacked the built-in type names `List`/`Map` (spec §5.1) — added to the type rule (no invented syntax) |

### Fixed in PR #12 (Phase 3 runtime/VM audit)
| ID | Finding (all with regression tests) |
|---|---|
| R-1 | **GC never collected anything** — `gc_mark_obj` walked each object's global `->next` chain, so marking any root marked every object; 30M short-lived strings OOM'd under 400 MB. Fixed with iterative cycle-safe gray-stack marking. |
| R-2 | Sweep accounting subtracted a fixed `sizeof(Obj)+64` per object, not the real size — would silently disable future collections once R-1 was fixed. Objects now record their exact `gc_alloc` size. |
| R-3 | `map_set`/`map_get`/`map_delete` probed until an empty slot — a table with no empty slot (delete-all, then insert/lookup) **spun forever**. Probes bounded by table size. |
| R-4 | `str_concat` added two `int` lengths unchecked (integer overflow → negative size). Now a graceful `text too large` fault. |
| R-5 | Verifier accepted `MAKE_CLOSURE` whose capture count ≠ child proto `n_upvals` → crafted `.pbc` indexed `cells[]` out of bounds. Rejected in verifier **and** VM. |
| R-6 | Module init protos with upvalues: `run_init` builds a zero-cell closure → `LOAD_UPVAL` OOB. Rejected in verifier and guarded in `run_init`. |
| R-7 | `setup_frame` grew the stack unbounded — nested 65535-local frames (verified-legal image) could request gigabytes. Now a graceful fault at `VM_STACK_MAX`. |
| R-8 | Interpreter `ip` range check missed negative offsets (defense in depth). |
| R-9 | **`print` of a self-containing list segfaulted** (infinite recursion in `value_to_text`) — any 3-line program. Now depth-limited (64) with bounded output. |

### Open
| ID | Severity | Finding |
|---|---|---|
| O-1 | ~~high~~ **RESOLVED 2026-12-14** | T-1: literal element join (spec §5.2) implemented — `[1,2.5]` is `List[Num]` and rejected by `List[Int]`; rule-2 `Any` edge kept as a documented dynamic escape hatch (stdlib `List[Any]` polymorphism depends on it); decision recorded in `docs/DESIGN-generics.md` |
| O-2 | ~~medium~~ **PARTIAL** | `por lint`/`por doc`/`por clean` now honest exit-2 stubs (no more misleading file-read error); real implementations = Phase 3 |
| O-3 | ~~medium~~ **RESOLVED (PR #12)** | Fuzzing infra shipped: 7 targets, corpus, repro driver, smoke in `make test`, libFuzzer CI job (smoke/differential grade — no coverage claims) |
| O-4 | ~~medium~~ **RESOLVED (PR #12)** | Clang + libFuzzer + macOS jobs added; macOS claims allowed only while its job is green |
| O-5 | medium | Docs set incomplete: installation, getting started, CLI reference, changelog, troubleshooting, comparison (Phase 11/13) |
| O-6 | medium | No user-facing test runner (`por test`) despite golden-test infrastructure (Phase 5) |
| O-7 | low | REPL has no persistent history/readline (documented) |
| O-8 | low | `-Wformat-truncation` notes at `-O1` (5 benign sites; default `-O2` clean) |
| O-9 | low | `src/format.c` naming misleading (it is the `.pbc` reader) — rename candidate with call-site sweep |

### Security posture (verified earlier + re-checked)
- zip-slip/path traversal, JSON depth/limits, pbc corruption, package
  checksums: previously fixed with regression tests (`tests/pkg.c`,
  negative pbc battery) — still green under ASan+LSan.
- Untrusted-input surfaces (lexer, parser, pbc loader, JSON, zip,
  manifest) now have negative tests **and** fuzz targets (PR #12);
  smoke/differential grade, no coverage claims.
- PR #12 hardening: verifier capture-count + init-upvalue rules, frame
  stack bound, bounded map probes, depth-limited printing, exact GC
  accounting. Residual (documented): `zip_extract`-to-disk not fuzzed
  (filesystem writes during runs) — read-only parsing and
  `zip_path_safe` are fuzzed; extraction covered by package tests.
- No secrets/credentials in repo; workflows least-privilege
  (`permissions: contents: read`); tests need no tokens (pkg E2E uses
  local mock registries).

## 4. Executed evidence (this session)

| Gate | Result |
|---|---|
| `make` (gcc 12.2 `-O2`) | 0 warnings |
| `make test` | unit **453/0**, pkg **149/0**, integration **41/41**, package **69/69**, examples **10/10**, fuzz-smoke **7/7** (post PR #12) |
| `make test-asan` | exit 0, 0 findings (leak detection on; includes ASan fuzz smoke) |
| fuzz validation | 7 targets × 6000 iters × 3 seeds under ASan/UBSan = 126k executions, 0 findings |
| `vscode` `npm test` | **89 passing**; grammar tests included |
| CI (`5a69e2d`, pre-merge of PR #9) | 5/5 jobs green (Ubuntu, ASan, Windows, VS Code) |
| Type probe battery (Phase 2) | 51 probes classified: 46 first-run matches, 2 bugs fixed, 1 pending approval, 4 wrong expectations |
| Linguist `languages.yml` (upstream @ `main`) | fetched and searched — see §5 |

## 5. GitHub Linguist recognition (Part 16) — audit result

Full status: `docs/GITHUB_LINGUIST_SUPPORT.md`. Summary:

- **Grammar:** `vscode/syntaxes/pooria.tmLanguage.json` exists
  (`source.pooria`, 14 patterns + 14 repository rules, all 31 spec
  keywords, comments/strings/numbers, 29 grammar tests). F-5 gap fixed.
- **Extension conflict:** Portugol remains registered for **`.por`**
  in upstream `languages.yml` (language_id 832391833). POORIA's migrated
  sources use `.pooria`, so the former `.por` collision is removed.
- **Hard blocker:** Linguist's published usage requirement is **≥2000
  indexed files for the extension in the last year (excluding forks)**.
  POORIA currently has **26 `.pooria` files in one repository** (plus its
  own forks, which are excluded by policy). The former `.por` usage audit
  must be rerun for `.pooria` before submission. Upstream explicitly
  closes PRs for very new/hobby languages.
- **Disposition:** contribution package prepared (entry draft, sample
  plan, grammar); **upstream PR deliberately NOT opened** — it would be
  closed per policy. No artificial usage will be manufactured. Track in
  `docs/GITHUB_LINGUIST_SUPPORT.md`.

## 6. Honest maturity assessment

Reliable core (compiler/VM/GC/tests/CI on two OSes) with a real
package manager and a working editor extension; the tooling layer
(fmt/lint/test-runner/debugger), fuzzing, macOS coverage, standalone
LSP, and the documentation set are the gaps between here and a
professional release. T-1's soundness decision and Linguist's usage
bar are the two items that cannot be closed by engineering alone.
