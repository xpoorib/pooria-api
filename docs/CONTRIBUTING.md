# Contributing to POORIA

Small phases, verified claims, honest reports.

## Build and test

```sh
make              # por — must be warning-free
make test         # unit + package unit + integration + package E2E + examples + ecosystem stdlib + fuzz smoke
make test-asan    # same suites under Address/UB sanitizers (slower)
```

Current counts (update this line when tests are added; exact numbers live
in `docs/STATUS.md`, the authoritative status document):
**496 language unit + 195 package unit; 50 integration + 69 package E2E
+ 12 examples + 36 ecosystem checks + 41 language API checks + 5 native
`por test` suites (incl. PooriaDB) + PooriaDB guards + 8 fuzz smoke targets.**

CI runs every push on **Ubuntu** (including an ASan/UBSan job) and on
**Windows (MSYS2 UCRT64)** — keep shell suites POSIX-first with
`cygpath`-guarded normalization, and never add a POSIX-only C API
without a `src/portable.h` shim.

## Ground rules

- **Never weaken or delete a test** to make CI green. Fix the code, or
  document a deliberate behavior change in `spec/POORIA.md` and the PR.
- **No fake features.** Commands are only exposed in `por help` after they
  work. Stubs print `not available in this release` and exit 2 — that is
  the honest placeholder, not a mock.
- **Don't claim** registry operation, self-hosting, or security
  certifications that have not been demonstrated by execution.
- **Verify docs against source.** Feature lists in README/ROADMAP/spec must
  match shipped behavior; counts come from running the suites, never from
  memory.
- **Breaking language changes** require a spec update in the same change.

## Style and mechanics

- C11 with gcc only (no Rust toolchain in this environment); build from the
  repository root (`gcc … -Isrc`), never `cd src`.
- `-Wall -Wextra -O2` must stay at zero warnings; `-fsyntax-only` is the
  fast gate while editing.
- Anchor scripted edits with asserts; a mismatched anchor must fail loudly
  instead of writing a partial patch.
- Commit in logical steps; one concern per commit; push only the session
  branch.

## Tests live where the risk is

- `tests/unit.c` — lexer/parser/sema/bytecode-format internals.
- `tests/pkg.c` — package primitives (sha256, semver, lockfile, resolver,
  zip extraction hardening against hostile archives…).
- `tests/integration.sh` — end-to-end CLI behavior on real files.
- `tests/package.sh` — package workflows against a local mock registry
  (no network, no tokens).
- `tests/stdlib.sh` — ecosystem modules, application framework, SDK
  commands (run through the real `por` binary, including a GC-stress pass).
- `tests/*_test.pooria` — native test programs executed by `por test tests`
  (crypto, database, framework, system/async).
- Every bug fix lands with a regression test that fails before the fix.

## Pull requests

Report, in order: what changed (files), which tests run (exact counts and
exit codes), what failed honestly, what is still deferred. The reviewer
should be able to re-run every claim from the PR text.
