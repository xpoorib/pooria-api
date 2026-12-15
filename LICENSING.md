# Licensing status

**The POORIA repository (compiler, VM, standard library, extensions,
package manager, SDK) currently has no project license.** No `LICENSE`
file exists at the repository root and GitHub reports no detected license.
This file records that fact and the pieces that are licensed; it is
**not** a license grant.

## Why this file exists

Choosing a license is a legal/product decision for the repository owner,
not something an engineering pass should pick on its own. Until the owner
selects one, the default copyright rules apply: the code is
"all rights reserved" and may not be redistributed or reused outside the
permissions granted by the owner.

## What is licensed, and under what terms

| Path | Component | License | Notes |
|---|---|---|---|
| `vendor/mbedtls/` | Mbed TLS 3.6.2 | Apache-2.0 OR GPL-2.0-or-later (dual) | Upstream `LICENSE` kept verbatim. |
| `vendor/sqlite/sqlite3.c`, `sqlite3.h` | SQLite 3.55.0 amalgamation | Public domain | SQLite's own terms; the amalgamation was obtained from the `mattn/go-sqlite3` repository, whose wrapper license (MIT) is kept as `vendor/sqlite/LICENSE-mattn-go-sqlite3.txt`. |
| `vscode/` | POORIA VS Code extension | MIT | `vscode/LICENSE`, `"license": "MIT"` in `vscode/package.json`. |
| everything else (`src/`, `ext/`, `lib/`, `tests/`, `examples/`, `docs/`, `spec/`, `tools/`, `fuzz/`, `bench/`, `Makefile`, …) | POORIA itself | **unlicensed — decision pending** | See below. |

## Decision needed (owner)

Pick one and add it as `/LICENSE` plus a `license` field where relevant:

1. **MIT** — matches the existing VS Code extension (`vscode/LICENSE`,
   copyright "pooria-language contributors") and is the least surprising
   choice for a language toolchain.
2. **Apache-2.0** — matches the Mbed TLS half of the dependency set and
   adds an explicit patent grant.
3. **Dual MIT / Apache-2.0** — common for compilers.
4. **Keep proprietary / all rights reserved** — then say so explicitly in
   the README so contributors and users are not misled.

Whatever is chosen, the vendored third-party notices above stay as they
are (they are independent of the project license), and `vscode/LICENSE`
may stay MIT or be aligned with the root choice.

## Until a license is chosen

- Do not describe the project as "open source" in a license sense; the
  repository is publicly visible, which is not the same thing.
- Contributions: by submitting a PR you agree your change may be
  distributed under whatever license the owner selects (document this in
  `docs/CONTRIBUTING.md` when the license is decided).
- `por publish` package manifests accept a `license` field for *packages*
  built with POORIA — that is unrelated to the toolchain's own license.
