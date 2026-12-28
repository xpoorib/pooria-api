# POORIA Engineering Audit — Phase 1

> **HISTORICAL RECORD.** This document captures the Phase 0–2
> era of the engineering audit (dated snapshots of test counts and
> findings). It is kept for provenance. **Current status lives in
> `docs/STATUS.md`**; the phase tracker is `docs/FINAL_ROADMAP.md`;
> the consolidated findings register is `docs/FINAL_ENGINEERING_AUDIT.md`.


Date: 2026-12-13 · Branch: `arena/e7904d41-pooria-language` · Toolchain: gcc 12.2.0,
GNU make, Node 22 (extension only).

## 1. Methodology

Sanitizer-first, evidence-based. Every finding below was reproduced on the real
`por` binary before any fix was written; nothing is inferred from reading alone.

1. **ASan/UBSan build** of `por` + `tests/unit`
   (`-fsanitize=address,undefined -fno-omit-frame-pointer`, LSan leak detection on).
2. **Unit suite** (165 checks) and **integration suite** under the sanitizer build —
   LeakSanitizer exit codes and stack traces identify every leaked allocation with
   its owning function.
3. **CLI repros**: `por run` / `por check` / `por build` / `por dis` on targeted
   inputs, plus error paths (unterminated string, bad numeric literal, 4 KiB of
   `/dev/urandom` as source, missing modules, duplicate declarations).
4. **Fuzz probes**: 12 single/multi-byte mutations of a valid `.pbc` (no crashes;
   the verifier rejects them), deep-nesting ladders (1k→50k), long chains,
   nested functions/blocks ladders to locate stack and time thresholds.
5. **Regression harness**: `make test-asan` (new target) rebuilds everything under
   ASan+UBSan, runs both suites with `detect_leaks=1`, then restores the normal
   build. Exit 0 means: no leaks, no invalid memory accesses, no undefined
   behavior, all checks green.

Evidence commands (all executed):

```
make test          # normal build
make test-asan     # full suite under ASan+UBSan+LSan
```

Post-fix results: `unit: 165 checks, 0 failures` · `integration: 31 passed, 0 failed`
· `make test-asan` exit **0** (both suites, zero sanitizer reports).

---

## 2. Findings

### F-1 · Every compile leaks its `Source` — **Severity: Medium** · Status: FIXED

- **Component**: `src/compile.c`, `src/source.c`
- **Repro**: `ASAN_OPTIONS=detect_leaks=1 ./por run hello.pooria` →
  `LeakSanitizer: 56 bytes in 3 allocation(s)`; traces:
  `source_from_string` ← `cs_compile_file` / `cs_compile_string` /
  `cs_compile_snippet` / `use_hook`.
- **Root cause**: `source_from_string` heap-allocates `name`, `text` and the
  struct; `source_free` existed but was never called anywhere in `src/`.
  Diagnostics (`Diag.file`) and AST nodes (`Node.file`) borrow `src->name`, so
  the lifetime must extend past diagnostics and the arena.
- **Solution**: `CompileSession` now owns a `Vec sources`; every creation site
  registers through `own_source()`. `cs_free` releases them **after**
  `diags_free` and `arena_free`, so no borrowed pointer outlives its owner.
- **Test**: `make test-asan` (LSan fails the run on any regression); previously
  failing integration cases (`data`, `stdlib`, `modules`, `exit-code`,
  `widening`, `gc-stress`) now exit 0.

### F-2 · Closure capture lists never freed — **Severity: Low** · Status: FIXED

- **Component**: `src/sema.c` (`capture_into`)
- **Repro**: unit suite under LSan → `192 bytes in … capture_into` (via
  `test_sema_closures`).
- **Root cause**: `FuncInfo` is arena-allocated (`funcinfo_new`) but its `caps`
  array grew with `por_realloc` — a heap pointer inside an arena object that no
  teardown path knew about.
- **Solution**: the capture list now grows inside the session arena (copy-grow,
  same pattern as the parser's token buffers); `arena_free` releases everything.
- **Test**: `make test-asan` (unit section) — LSan clean.

### F-3 · Parser error exits leak the current token — **Severity: Low** · Status: FIXED

- **Component**: `src/parser.c`, `src/lexer.c`
- **Repro**: any program with a syntax error under LSan → `2 bytes … scan_raw`
  (`lex` of an identifier/string) — `advance()` frees the previous token only
  when the *next* token is fetched; fail-fast aborts leave `p->cur` alive.
- **Root cause**: no parser teardown; `parse_program`/`parse_expression` returned
  on panic with a live token.
- **Solution**: `parser_finish()` releases `p->cur` on every entry-point exit
  (success and failure), resetting it to `TK_EOF`.
- **Test**: `make test-asan`.

### F-4 · `use_hook` leaks on failure paths — **Severity: Low** · Status: FIXED

- **Component**: `src/compile.c`
- **Repro**: `use` of a missing module under LSan → `33 bytes … use_hook`
  (the `cand` path buffer); any `use` statement → `2 bytes … dir_of`.
- **Root cause**: (a) the `cannot load module` path freed `resolved` but not
  `cand`; (b) `dir_of(src->name)` passed into `compile_unit` was never freed.
- **Solution**: `free(cand)` on the failure path; the `dir_of` result is owned
  and freed by `use_hook`.
- **Test**: `make test-asan`.

### F-5 · `.pbc` loader strings never freed — **Severity: Medium** · Status: FIXED

- **Component**: `src/format.c`, `src/bc.c`, `src/bc.h`
- **Repro**: `por build x.pooria -o x.pbc && ASAN_OPTIONS=detect_leaks=1 ./por run x.pbc`
  → `52 bytes in 2 allocations` from `rd_str` ← `pbc_load` (module/proto names);
  same for `por dis`.
- **Root cause**: `image_free` releases the *arrays* (`global_names`,
  `param_names`, `field_names`) and the const pool, but the loader's `rd_str`
  results are fresh heap strings — while *compiled* images borrow those pointers
  from the const pool/arena. Two ownership models, one free path.
- **Solution**: `Image.owned` — a string list the loader appends to at every
  `rd_str` site (module/proto/record names, global/param/field name tables).
  `image_free` frees the list; compiled images leave it empty, so no double free.
- **Test**: `pbc-run` and `pbc-dis` integration cases under `make test-asan`.

### F-6 · Stack overflow on deeply nested input — **Severity: High (crash)** · Status: FIXED

- **Component**: `src/parser.c`, `src/sema.c`
- **Repro** (ASan build, before fix):

  | input | result |
  |---|---|
  | `print(` × 20000 … `)` × 20000 | `AddressSanitizer: stack-overflow` in the parser |
  | `let x be 1+1+…` × 30000 | `stack-overflow` in `sema_binary`/`sema_expr` |
  | `while true do` × 15000 … | past ~10000 levels: overflow / unbounded recursion |

  Ladders: expressions parse fine at 15000 and crash at 20000; chains analyze
  fine at 20000 and crash at 30000 (measured, ASan).
- **Root cause**: recursive-descent parsing (~7 C frames per expression level,
  ~10 per block level) and recursive `sema_expr` over left-deep chains — no
  depth bound anywhere.
- **Solution**: three guards, each well below the measured crash point and
  above the measured safe point, failing with a normal diagnostic:
  - parser expression depth **12000** (`parse_unary` wrapper) →
    `expression too deeply nested (limit 12000)`;
  - parser block depth **10000** (`parse_block_until` wrapper) →
    `blocks nested too deeply (limit 10000)`;
  - sema expression depth **16000** (`sema_expr` wrapper, reported once) →
    `expression too deeply nested (limit 16000)`.
  Documented in spec §9.
- **Test**: integration `limit-expr-nesting{,-msg}`, `limit-chain{,-msg}`,
  `limit-block-nesting{,-msg}` — status 1 with the exact message (a crash would
  exit 134/139 and fail the status assertion).

### F-7 · Lexer position scan made large files O(n²) — **Severity: High (performance)** · Status: FIXED

- **Component**: `src/lexer.c`, `src/lexer.h`
- **Repro** (before fix): 10000 nested valid functions (~800 KiB) —
  `por check` spent **~48 s inside the parser alone** (phase timestamps:
  enter → parsed = 48.3 s; sema 0.02 s; codegen 2.6 s). Growth was quadratic:
  n=5000 → 14 s, n=10000 → 53 s.
- **Root cause**: `mk()` called `loc_at()` for **every token**, and `loc_at`
  rescanned the source **from byte 0** to the token offset — O(offset) per
  token, O(file × tokens) overall — despite the comment claiming incremental
  tracking.
- **Solution**: real incremental counters (`lx->line`, `lx->col`, `lx->loc_pos`);
  token starts are monotonically increasing, so each byte is scanned at most
  once — O(file) total. All line/col diagnostics unchanged (unit + integration
  position tests green).
- **Test**: same nested-10k input now completes in **< 0.1 s**; full suites green.

### F-8 · `.pooria` fallback skipped for paths containing `..` — **Severity: Medium** · Status: FIXED

- **Component**: `src/compile.c` (`use_hook`)
- **Repro** (before fix): `use "../pkg/lib/util".` →
  `cannot load module "../pkg/lib/util"` although `util.pooria` exists
  (the extension probe `!strchr(path, '.')` saw the dots in `..`).
- **Root cause**: extension detection tested the whole path instead of the
  basename.
- **Solution**: decide on the basename after the last `/`.
- **Test**: integration `import-parent-por-ext` (`use "../pkg/lib/util"` → runs,
  prints `42`).

### F-9 · No import sandbox — **Severity: Info (deferred by design)** · Status: DOCUMENTED

- **Component**: `src/compile.c` (`use_hook`)
- **Repro**: `use "../../../../../../tmp/evil2/secret.pooria".` from a nested
  directory **loads the file** (2 modules compiled).
- **Assessment**: quoted relative imports resolve against the importing file's
  directory with OS-level `..` handling — the same semantics as ES modules and
  Python relative imports. There is no "project root" concept in 0.1 and
  relative traversal is legitimate local usage, so **no behavior change now**.
  **Requirement before Phase 9 (package manager)**: third-party package code
  must resolve imports inside its own package directory only.
- **Test**: n/a (behavior recorded here; revisit with the package manager).

---

## 3. Verified OK (evidence, no action needed)

| Area | Evidence |
|---|---|
| Bytecode verifier | `image_verify` invoked on compile **and** `.pbc` load (`finish`, `pbc_load`); 12 mutated `.pbc` files → clean rejections, **zero crashes** |
| VM safety | div/mod by zero, `INT64_MIN / -1`, `__builtin_add_overflow` arithmetic, list/map index bounds, `VM_MAX_FRAMES` — all raise POORIA errors |
| Malformed sources | unterminated string, `0x.5zz`, 4 KiB random bytes → diagnostics, exit 1, no crash |
| Duplicate declarations | `let x … let x` → `'x' is already declared in this scope` |
| GC roots | stack `0..top`, `mod_objs`, `error_val` documented and implemented; const pool is plain image memory, not GC objects (verified at `vm.c` OP_CONST / record paths) |
| `loading` cycle keys | push/pop balanced around `compile_unit`; freed after pop — no use-after-free (traced) |
| Line/col diagnostics | unit lexer tests + integration error tests unchanged after the incremental-lexer rewrite |

## 4. Known limitations (deferred, not defects)

1. **Fail-fast parsing** — the first syntax error aborts the file
   (`parse_program` returns on panic); no error recovery or multi-error
   reporting yet. Candidate for Phase 2 (core stability).
2. **REPL session growth** — snippet sources and the compile arena live for the
   whole REPL session (bounded, per-snippet accumulation). Acceptable for 0.1;
   revisit with session compaction.
3. **`-Wformat-truncation` at `-O1`** — five benign `vsnprintf(NULL, 0, …)`
   sites (`common.c`, `lexer.c`, `parser.c`, `sema.c`, `vm.c`); no effect at
   the default `-O2` build, no runtime impact.
4. **Nested-function check cost** — after F-7, a valid 10000-deep nesting checks
   in <0.1 s; deeper inputs hit the block guard (F-6) instead.

## 5. Deliverables of this phase

- Fixes F-1 … F-8 (code), F-9 (documented policy).
- `make test-asan` Makefile target — sanitizer CI hook (Phase 11 seed).
- Regression tests: 7 new integration cases (3 limit pairs + import fallback).
- This document; spec §9 now records the three nesting limits.
- Final state: `make test` → 165/0 + 31/0 (0 warnings), `make test-asan` → exit 0.


---

# Phase 2 addendum (2026-12-14): package-manager era re-audit

Baseline re-verified before any change: `make` 0 warnings; `make test`
165/0 + 149/0 + 31/31 + 65/65; `make test-asan` exit 0.

## A. Findings and fixes

| ID | Severity | Finding | Status |
|---|---|---|---|
| P-1 | High | Parser was fail-fast (limitation 4.1): only the *first* syntax error of a file was reported, while sema already reported all type errors | **Fixed** — statement-level recovery in `parse_program` (`sync_top`), capped at 10 syntax errors/file; contract unchanged (any error ⇒ parse fails). Unit + integration tests |
| P-2 | High (security) | Audit F-9 required package containment *before* the package manager; PR #4 shipped packages without confining quoted imports, so package code could `use "../../.."` out of its directory | **Fixed** — lexical path normalization + `path_within` check in `use_hook`; escaping imports fail with `import "…" escapes package '…'`. Project code unaffected. E2E tests (escape refused, same-package import allowed) |
| P-3 | Medium | Malformed-bytecode negative coverage was one ad-hoc CRC flip in integration; master prompt asks for a permanent malformed-`.pbc` battery | **Fixed** — unit battery: empty/short/bad-magic/bad-version/length-mismatch/CRC/truncated-payload/const-count-bomb + CRC-repaired byte-flip property cases (crash-free under ASan); integration adds bad-magic and truncated CLI cases |
| D-1 | Doc | ROADMAP Stage 1 claimed "165 unit checks and 24 integration tests" (stale since the audit fixes) | **Fixed** |
| D-2 | Doc | `docs/architecture.md` module section predated packages (no walk-up, no containment) | **Fixed** |
| D-3 | Doc | No contribution/testing guide (master prompt item 13) | **Fixed** — `docs/CONTRIBUTING.md` |

## B. Still deferred (honest list)

1. **REPL session growth** (Phase 1 limitation 4.2) — unchanged.
2. **`-Wformat-truncation` at `-O1`** (Phase 1 limitation 4.3) — unchanged;
   default `-O2` build stays warning-free.
3. **Bare-name import sandbox** — F-9 confinement covers *quoted* imports of
   package code; a package importing another package by bare name walks up to
   the app root by design (lock-pinned, integrity-checked). Documented.
4. **Tooling** — `fmt`, `test`, `linter`, `lsp`, `dbg` remain declared stubs
   (exit 2, "see ROADMAP.md"); the VS Code extension covers grammar,
   diagnostics and its own formatter only.
5. **Benchmarks** — no reproducible benchmark harness yet (master prompt
   item 11); must exist *before* any optimization work.
6. **Stdlib audit pass** (master prompt item 7) — no full consistency/error-
   handling audit of `lib/*.pooria` has been run since the backend phase.

## C. Final state of this addendum

`make test` → **197 unit + 149 package unit + 34 integration + 69 package
E2E**, 0 failures, 0 warnings; `make test-asan` → exit 0.
Limitation 4.1 (fail-fast parsing) is **resolved** by P-1 above.


---

# Phase 3 addendum (2026-12-14): type-system conformance, stdlib audit, benchmarks

Baseline before changes: 197/149/34/69 green, 0 warnings.

## A. Findings and fixes

| ID | Severity | Finding | Status |
|---|---|---|---|
| T-1 | High (correctness) | `type_compatible` accepted `Nil` into **every** type, violating spec §5.3 rule 2 ("nil flows only into Any"): `let x as Text be nil.` type-checked (the VM later raised a runtime fault, so no memory-safety hole — but static typing failed its job) | **Fixed** in `src/type.c`; spec rule 2 reworded; 29 new unit checks (full §5.3 compatibility matrix + nil-annotation table cases) |
| S-1 | High (stdlib) | `lib/Files.pooria` called bare `split` instead of `Strings.split` — `use Files.` failed to compile for **every** program; no test exercised the Files module | **Fixed**; new `files-roundtrip` integration test (write/read/append/exists/is_file/is_dir/list/mkdir/remove + catchable `io` error) |
| S-2 | High (DoS) | `Strings.count(t, "")` looped forever (`find("")` returns 0 and the empty needle never advanced `pos`) — any program with user-supplied needles could hang | **Fixed** (empty needle counts 0, documented); covered by `stdlib-edges` |
| D-4 | Doc | README claimed spec includes the "stdlib surface"; spec had no standard-library section | **Fixed** — new **spec §12** documents all six modules with audited edge semantics (slice clamping, find -1/0, non-overlapping count, sort in place, repeat guards, `io`/`fault` error model, monotonic clock, date map keys) |
| P-4 | Missing | No benchmark harness (master prompt item 11; deferred three times) | **Fixed** — `bench/` (7 programs + deterministic 2000-function compile target), `bench/run.sh` (median/min of 7 runs after warmup, µs), `make bench`, methodology + honesty rules in `bench/README.md` |

Also verified by probing (no defects found): `str_slice` clamping,
`str_find`/`str_replace`/`str_split` empty-pattern handling, `str_repeat`
size guards, `list_insert`/`list_remove_at` bounds faults (all catchable),
`Math.sign/clamp/floor/log`, `Time.clock` monotonicity.

## B. Still deferred

Unchanged from the Phase 2 list: REPL session growth, `-Wformat-truncation`
at `-O1`, bare-name package import policy (documented), tooling stubs
(`fmt`/`test`/`lsp`/`dbg`), linter, debugger, and a cross-language
benchmark harness (explicitly out of scope per `bench/README.md`
honesty rules). Windows CI was completed in Phase 4 below.

## C. Final state of this addendum

`make test` → **226 unit + 149 package unit + 36 integration + 69 package
E2E**, 0 failures, 0 warnings; `make test-asan` → exit 0;
`make bench` → 9 cases, baseline recorded in this PR.


---

# Phase 4 addendum (2026-12-14): Windows compatibility + cross-platform CI

Baseline before changes: Linux green (226/149/36/69, ASan clean, 0
warnings); no Windows build existed; CI explicitly declined to claim a
Windows runner.

## A. Findings and fixes (each verified by the Windows CI job)

| ID | Severity | Finding | Fix |
|---|---|---|---|
| W-1 | Blocker | POSIX-only APIs: two-arg `mkdir`, `lstat`, `PATH_MAX`, unconditional `<sys/wait.h>`, `fork`/`execvp`/`setenv` subprocesses, `mkstemp`, `mkdtemp` | `src/portable.h` shims; `_spawnvp` subprocess implementations in `publish.c` and `http.c` (still no shell); C11 `"wbx"` exclusive-create temp files; portable `mktmp` in tests |
| W-2 | Blocker | MSYS2 path forms: native `por.exe` sees argv converted by the runtime but not env values, `file://` URLs in JSON, or text inside generated `.pooria` files | both shell suites normalize `$TMP` once with `cygpath -m` so bash, the CRT and expected-output comparisons agree; Linux has no `cygpath` and stays byte-identical |
| W-3 | Blocker | `./tests/unit` → `tests/unit.exe`: bash does not exec a slash-path without the suffix | `EXEEXT` in the Makefile run recipes; `./por.exe` fallbacks in the suites; CI steps call `.exe` explicitly |
| W-4 | High | Windows CRT text mode translated `\n` → `\r\n` on redirected stdout — every golden-output comparison failed | `cli.c` sets stdout/stderr `_O_BINARY` when not a tty (LF for pipes/files, CRLF for interactive consoles; stdin stays text) |
| W-5 | High | 1 MB default Windows stack exhausted before the spec §9 nesting guards fired (exit 127, no diagnostic) | link with `-Wl,--stack,33554432` on Windows; guard thresholds unchanged |
| W-6 | Medium | `TEMP` arrives with backslashes (`D:\a\_temp\…`) and leaked raw into `file://` URLs inside JSON fixtures (invalid escapes) | `mktmp` normalizes roots to `/` (the CRT accepts `/` everywhere); production JSON writer already escaped correctly |
| W-7 | Low | CI blind spots: `make` builds only `por`; `cmp` missing from MSYS2 base; raw step logs unreachable from the sandbox | Build step builds all three binaries; `diffutils` added; each suite emits `::error::` annotations readable via the API; diagnostics notice prints uname/link flags |
| W-8 | Doc | README claimed platforms never verified; docs said "Windows: not yet verified" | README platform row, ROADMAP shipped row, package-manager/package-security platform sections updated to the verified state |

## B. Still deferred

REPL session growth, `-Wformat-truncation` at `-O1`, bare-name package
import policy (documented), tooling stubs (`fmt`/`test`/`lsp`/`dbg`),
linter, debugger, cross-language benchmark harness, **macOS CI**,
**MSVC support**, and **CI coverage for http(s) fetches on Windows**
(`curl.exe` path is implemented but only `file://` registries run in CI).

## C. Final state of this addendum

GitHub Actions on `204df20`: `build + test (Ubuntu)` ✅ ·
`ASan/UBSan + leak detection (Ubuntu)` ✅ ·
`build + test (Windows, MSYS2 UCRT64)` ✅ — all four suites on both
platforms (226 + 149 + 36 + 69), 0 failures. Local Linux: same counts,
0 warnings, `make test-asan` exit 0.


---

# Phase 0 — repository baseline audit (2026-12-14, 12-phase mission)

Scope: full re-inspection under the 12-phase production mission. Prior
addenda (Phases 1-4 of earlier rounds) remain the historical record of
fixed findings; this section records the **current open baseline**.

## 0.1 Provenance

PR #6 (Windows/CI) was merged by the owner as `a8a63d0`; the platform
then reset this session branch to `efef743` (mixed reset, working tree
intact). Recovery verified **byte-identical** (149/149 blob hashes vs
`origin/main`) before `git reset --hard origin/main`. All evidence below
was collected at `a8a63d0`.

## 0.2 Baseline evidence (all executed)

| Gate | Result |
|---|---|
| `make` (gcc 12.2, -O2) | exit 0, **0 warnings** |
| `make test` | exit 0 — unit **226/0**, pkg **149/0**, integration **36/36**, package E2E **69/69** |
| `make test-asan` | exit 0 — 0 sanitizer findings |
| `vscode/ npm test` | **89 passing** (after `npm install`; fresh checkouts have no `node_modules`) |
| `make bench` | 9 cases, harness operational (machine-dependent, no cross-language claims) |
| `examples/*.pooria` | stats OK, wordcount OK, **fizzbuzz FAILS to compile** |
| GitHub Actions `main` | CI ✅ (Ubuntu, ASan, Windows) · **Package validation ❌ (exit 127)** |
| Stubs | `fmt`/`test`/`lsp`/`dbg` exit 2 with honest message ✓ |
| `grep TODO/FIXME/HACK src/` | none ✓ |

## 0.3 Open findings (severity-classified)

### Critical
None open. All prior criticals (leaks, UAF, zip/parser attacks, nil
conformance, Files module, count hang) are fixed with regression tests
in earlier addenda.

### High
| ID | Finding | Evidence |
|---|---|---|
| H-1 | **README's opening FizzBuzz snippet does not compile** — `else` + newline + `if` is absorbed as an `else if` chain (one shared `end`), but the snippet closes each level separately | extracted ```pooria block → `por check` exit 1, `line 15: unexpected 'end' at top level` |
| H-2 | **`examples/fizzbuzz.pooria` does not compile** — same defect; the flagship example is broken | `por check examples/fizzbuzz.pooria` exit 1 (identical diagnostic) |
| H-3 | **Specification self-contradiction**: §6 grammar (`if_stmt := … { "else" "if" … } … "end"`, line 345) matches the parser (chain, one `end`); §11 EBNF (line 564, recursive `else ( if_stmt | block )`) mandates the nested form with per-level `end`s. README and the example follow §11 and are invalid under the implementation; §1.1 follows §6 | `spec/POORIA.md` lines 345 vs 564; parser behavior |
| H-4 | **Package-validation workflow fails on `main`** (exit 127): step runs `./tests/pkg` but `make` builds only `all: por` — the binary never exists. Red quality gate since the workflow's introduction; raw logs live on a host unreachable from this sandbox, diagnosed from the workflow file + exit code | run `49284730854`, job `validate`, exit 127; `Makefile: all: por` |

### Medium
| ID | Finding |
|---|---|
| M-1 | No test or CI job compiles/runs `examples/*.pooria` — H-2 went undetected |
| M-2 | VS Code extension tests (89) are **not wired into any CI workflow** |
| M-3 | No fuzzing infrastructure (lexer/parser/`.pbc`/JSON/zip) |
| M-4 | No macOS CI; macOS support remains "expected, unverified" |
| M-5 | No clang CI job (GCC only) |
| M-6 | CHANGELOG, migration guide, installation docs, tutorial, language-comparison document absent (mission Phase 11 deliverables) |
| M-7 | REPL session growth (snippet sources + arena live for the whole session) — deferred since Phase 1, still open |
| M-8 | Windows `curl.exe` http(s) path implemented but CI-proven only for `file://` registries (documented boundary) |

### Low
| ID | Finding |
|---|---|
| L-1 | `-Wformat-truncation` notes at `-O1` (5 benign sites; default `-O2` clean) |
| L-2 | Bare-name package imports walk to the app root by design (documented F-9 scope; quoted imports confined) |
| L-3 | Fresh checkouts need `npm install` before `vscode` tests; no contributor doc says so beyond script comments |

### Informational
- Stubs are honest (exit 2, ROADMAP pointer) — no fake functionality.
- No `TODO/FIXME/HACK` markers in `src/`.
- Bench harness exists with methodology + honesty rules (`bench/README.md`).
- Prior findings F-1..F-9, P-1..P-4, T-1, S-1..S-2, D-1..D-4, W-1..W-8: all fixed and covered by tests (see earlier sections).

## 0.4 Missing-test inventory

1. examples compile+run gate (would catch H-2 class defects)
2. fuzz targets (mission Phase 8)
3. `vscode` suite in CI (M-2)
4. clang build job (M-5)
5. macOS job (M-4, needs a runner decision)
6. cross-validated REPL multi-session behavior beyond the single 42-check

## 0.5 Doc-vs-implementation discrepancies

- H-1/H-2/H-3 (above) — the only **incorrect** claims found.
- README lacks an Installation section (mission Phase 11).
- No CHANGELOG/versioning policy document yet (ROADMAP has a Versioning sketch).
- All other README/ROADMAP/spec claims re-verified against source this round (tests counts, package commands, limits, stubs) and match.


---

# Phase 1 — quality gates and correctness (2026-12-14) — PR #8

All Phase 0 findings re-verified by reproduction before fixing
(rule: never assume an audit finding is still valid). Findings
closed: H-1, H-2, H-3, H-4, M-1, M-2, M-7.

## 1.1 Verified reproductions

| Finding | Reproduction |
|---|---|
| H-1 | README ```pooria block → `por check` exit 1, `line 15: unexpected 'end'` |
| H-2 | `por check examples/fizzbuzz.pooria` exit 1, same diagnostic |
| H-3 | `spec/POORIA.md` line 345 (chain, one `end`) vs line 564 (recursive, per-level `end`) |
| H-4 | `make` then `./tests/pkg` → 127 (Makefile `all: por` builds no test binary) |
| M-1 | no workflow/Makefile target compiles `examples/` |
| M-2 | no workflow mentions `npm`/`vscode` |
| M-7 | `src/repl.c` held one CompileSession: every snippet's `Source` and AST arena lived until exit |

## 1.2 Fixes

- **H-1/H-2/H-3 (docs + spec, no parser change):** README snippet and
  `examples/fizzbuzz.pooria` rewritten in chain form; §11 EBNF line 564
  aligned to the §6 chain grammar (the form the parser implements and
  §1.1 uses); new §6 prose documents that `else` directly followed by
  `if` — across line breaks — is a chain link sharing one `end`, so an
  else block cannot begin with a nested `if`. **Compatibility:** zero
  semantic change; previously "valid-looking" nested writes were already
  rejected by the compiler, so no working program changes meaning.
- **H-4:** `package-validation.yml` build step now
  `make por tests/unit tests/pkg`.
- **M-1:** new `tests/examples.sh` — every `examples/*.pooria` must
  `check` and `run`, FizzBuzz output sanity, and the README opening
  snippet must compile; wired into `make test` and `make test-asan`.
- **M-2:** new `vscode` CI job (`npm ci`, `npm test`) plus a
  **generated-stdlib sync check**: `npm run gen:stdlib` then
  `git diff --exit-code -- vscode/lib` fails the job if committed
  fixtures drift from `lib/*.pooria`.
- **M-7 (REPL session growth):**
  - `CompileSession.a_round`: parser ASTs now allocate in a per-round
    arena; `cs_end_round()` frees diagnostics, releases every owned
    `Source` and resets the round arena after each snippet. Persistent
    state (symbols, globals, image) stays in `a`.
  - `sema.c`: the two `FuncSig.name` sites that pointed into AST nodes
    now `arena_strdup` (null-safe: anonymous function expressions keep
    `NULL` names as before) — found by the new test, which crashed the
    first implementation exactly there under ASan.
  - Invariant (documented in `compile.h`): dead AST nodes from earlier
    rounds may reference released source names but are never read again.
  - **Residual (accepted, documented):** rounds whose sema *fails* leave
    rolled-back symbol garbage in the persistent arena — small, only on
    error, not reset without a transactional-arena redesign.

## 1.3 Regression tests added

- `test_repl_session_bounded` (unit, +195 checks): 64 declaration
  rounds assert `sources.len == 0` and `a_round.head == NULL` after
  every round, then prove later snippets still resolve earlier
  functions/globals, and issue an **arity diagnostic after
  reclamation** that prints the copied signature name (ASan fails the
  old behavior).
- `tests/examples.sh` (8 checks) — examples + README gate.
- Manual REPL smoke: 1000 rounds, multiline input, error recovery,
  post-reclamation arity error (`function 'addx' expects 1 argument
  but got 2`), `:q` — exit 0.

## 1.4 Evidence (all executed)

| Gate | Result |
|---|---|
| `make` (gcc 12.2, -O2) | 0 warnings |
| `make test` | unit **421/0**, pkg **149/0**, integration **36/36**, package **69/69**, examples **8/8** |
| `make test-asan` | exit 0, 0 findings (leak detection on) |
| `vscode/ npm test` | 89 passing |
| Workflow YAML | all 4 workflows parse; `ci.yml` jobs: build-and-test, asan, windows, **vscode** |

## 1.5 Remaining open from Phase 0 (not Phase 1 scope)

M-3 fuzzing (Phase 8), M-4 macOS CI + M-5 clang (Phase 9), M-6 docs set
(Phase 11), M-8 Windows http CI coverage (Phase 9), L-1/-Wformat-truncation
at `-O1` (benign, default -O2 clean), L-2 bare-name import policy
(documented), L-3 `npm install` prerequisite (now covered by the CI job
using `npm ci`).


---

# Phase 2 — type system audit (2026-12-14) — PR #9

Method: spec §5-§7 promises cross-checked against a 51-probe battery
(valid/invalid programs with expected outcomes), plus runtime probes
for every static acceptance. Every Phase 0-era assumption about the
type system was re-verified from source and by execution.

## 2.1 Probe results

46/51 probes matched spec expectations on first run. The six
deviations classified into three real findings and four probe
expectation errors (spec checked, compiler correct):

| Probe | Verdict |
|---|---|
| `for k in {map}` / `for c in "text"` accepted | **correct** — spec §6.1 allows Map/Text iteration |
| `t[0]` on Text accepted | **correct** — spec §5.5 allows Text indexing |
| `a + 2.5` where `a` was inferred `Int` (not `Any`) rejected | **correct** — spec §5.4: mixed Int/Num kinds are errors for statically known operands |
| `1 == "a"`, `if "text"`, Void-into-Int | **correct** — §5.5/§5.6/§5.3 as written |
| `let l as List[Int] be [1, 2.5]` accepted | **T-1** — see below |
| `function even ... odd` (mutual recursion) rejected | **T-2** — fixed |
| `Any + Num` rejected | **T-3** — fixed (spec §5.3 promised coercion) |

Runtime probes (all spec-conformant): integer overflow, division by
zero and recursion depth raise clean runtime faults (spec §9);
`Int`-typed slots receiving `Any`-held `Num` coerce gracefully via
tagged dispatch; Text indexing returns the character.

## 2.2 Findings and dispositions

### T-1 (high, BREAKING FIX PROPOSED — awaiting approval)
Mixed list/map literals join to `Any` on any element mismatch, and
`Any` flows into every type position (spec §5.3 rule 2), so
`let l as List[Int] be [1, 2.5]` compiles and holds a `Num` at
runtime. Static contract violated; execution stays memory-safe
(runtime coercion). Full analysis + three options in
`docs/DESIGN-generics.md` — **not implemented** because every fix
changes accept/reject behavior (breaking per mission rules).

### T-2 (high, FIXED): no mutual recursion
Top-level function signatures were only visible after their
declaration point, so `even`/`odd` forward references failed with
"undefined name". Fixed by a hoist pass in `sema_analyze`: type
declarations (in source order) and function signatures are registered
before statements run; execution order is unchanged (closures still
created at their declaration line). Items whose types are not yet
resolvable (module-qualified names from a later `use`) defer to the
normal in-order pass — zero behavior change for them. Spec §4.2 now
documents hoisting, the execution caveat, and the record-order rule.

### T-3 (high, FIXED): `Any` arithmetic/comparison
Spec §5.3 promises that "a mixed Int/Num pair arriving through `Any`"
is coerced by arithmetic/comparison, but the checker rejected every
`Any` operand. Fixed: comparisons accept an `Any` operand (runtime
validates kinds); arithmetic accepts `Any` with `Int`/`Num`/`Any` and
is statically `Num` — codegen emits `OP_TONUM` so an all-Int runtime
pair materializes a `Num` value (`1 as Any + 3` prints `4.0`, not
`4`), preserving the §5.3 slot discipline. `Any + Text` stays a
compile error (spec only promises numeric coercion).

## 2.3 Areas audited with no defects found

- Compatibility matrix (nil-only-into-Any, Int→Num widening at
  annotation/argument/return/field, List/Map covariance per rules 4-5)
- Inference (§5.4): `let` inference, required parameter/field types,
  nil-needs-annotation
- Scope (§5.7): block shadowing, sibling isolation, duplicate
  declaration errors, closure capture by reference, prelude fallback
- Records: missing/extra/unknown fields, field-type mismatches,
  `set` type checking
- Return/break/continue placement, always-returns analysis, Void
  rejection in value positions
- Equality across incompatible types, strict `Bool` conditions (§5.6)

## 2.4 Residual / accepted

- Spec-legal covariance+`Any` unsoundness for non-numeric mixes
  (`List[Text] ← [1, "s"]`) — documented in the generics proposal.
- Function *bodies* may not reference top-level `let`s declared after
  the function (variables are not hoisted — initialization-order
  semantics; spec §5.7 note follows from §4.2's execution rule).
- Probe batteries live in `/tmp` (session artifacts); durable coverage
  is in `tests/unit.c` (425 checks) and `tests/integration.sh`
  (38 checks).

## 2.5 Evidence (executed)

| Gate | Result |
|---|---|
| `make` (gcc -O2) | 0 warnings |
| `make test` | unit **425/0** (+4), pkg 149/0, integration **38/38** (+2), package 69/69, examples 8/8 |
| `make test-asan` | exit 0, 0 findings |
| Phase 1 suite re-run post-refactor | green (hoisting touched sema order; all prior tests pass) |
| Manual runs | mutual recursion `true/false`; `Any+2.5 → 3.5`, `Any+3 → 4.0`, `Any<10 → true` |
