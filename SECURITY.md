# Security Policy

## Reporting a vulnerability

POORIA is an open-source language implementation (compiler, VM, standard
library, package manager and extensions). If you find a security defect —
memory-safety issue in the compiler/VM/extension layer, bytecode-verifier
bypass, package-manager or archive-extraction escape, credential leak,
TLS/HTTP weakness, or anything else with a plausible impact — please
report it **privately** rather than opening a public issue.

**Preferred channel:** GitHub's private vulnerability reporting on the
repository:

> **Security** tab → **Report a vulnerability**
> (`https://github.com/xpoorib/pooria-language/security/advisories/new`)

This creates a private advisory visible only to you and the maintainers,
and is the only reporting channel this project can offer without
inventing a private contact address.

If GitHub's private reporting is unavailable to you, open a minimal
**public issue** that says only "security issue, please enable private
reporting / contact me" without details, and wait for a maintainer to
respond with a private channel.

Please do **not** include exploit details in a public issue, PR, commit
or discussion.

## What to include

- Affected component (compiler, VM/GC, verifier, stdlib module, SDK
  command, package manager, VS Code extension) and version/commit.
- A minimal reproducer (POORIA source, `.pbc` bytes, archive, manifest,
  or command line) and the observed result.
- Impact assessment (crash, memory corruption, file write outside the
  project, credential exposure, remote code execution, …).
- Any suggested fix, if you have one.

## Scope

In scope:

- **Compiler / VM / runtime** (`src/`, `ext/`): memory-safety defects,
  verifier bypasses, crashes from untrusted input, infinite loops.
- **Package manager** (`src/pkgman.c`, `src/zip.c`, `src/registry.c`,
  `src/http.c`, …): path traversal, archive escapes, integrity-check
  bypasses, credential exposure in logs/argv, denial of service via
  unbounded inputs.
- **Standard library / ecosystem modules** (`lib/`, `ext/`): crypto
  misuse, TLS verification bypass, SQL injection through the `Database`
  module, HTTP request smuggling/response splitting, session or token
  forgery in the `App` framework.
- **VS Code extension** (`vscode/`): command injection, arbitrary code
  execution through compiler invocation, unsafe path handling.

Out of scope (see `docs/ECOSYSTEM-SECURITY.md` and
`docs/package-security.md` for the documented threat model and residual
risks):

- Issues that require an attacker to already control the user's machine,
  environment variables, or the contents of a local project directory
  they own.
- Denial of service through intentional resource exhaustion in a program
  the user chose to run.
- The documented limitations listed in those two documents (single
  threaded HTTP server, cooperative (non-parallel) async, terminal-only
  UI, SQLite-only database backend, no built-in CSRF helper, no TLS
  listener in `Web.pooria`).

## Known areas audited and hardened

These were reviewed and fixed during development; regressions are
welcome as private reports:

- Archive extraction: traversal, absolute paths, drive letters,
  backslashes, symlinks, duplicate entries, header-swap, size/count
  bombs, CRC mismatches (`src/zip.c`, `tests/pkg.c` hardening tests).
- Bytecode loading: bounds-checked reader, CRC check, structural +
  control-flow + stack-discipline verifier (`src/format.c`,
  `src/verify.c`, `fuzz/` `pbc` target).
- GC rooting in native code (`POR_GC_STRESS=1` regression runs in
  `tests/stdlib.sh`).
- TLS verification on by default, TLS 1.2 floor
  (`ext/mbedtls_cfg/mbedtls_config.h`).
- Parameterised SQL in the `Database` module; identifier validation in
  the framework's ORM helpers.

See `docs/ECOSYSTEM-SECURITY.md` for the full invariant list and
`docs/package-security.md` for the package-manager threat model.

## Disclosure process

- The maintainers will acknowledge a private report as soon as they can
  (no guaranteed SLA — this is a volunteer project).
- Fixes land on a branch with a regression test; the advisory is
  published together with the fix when the reporter and maintainers
  agree on timing.
- Credit is given to the reporter in the advisory and CHANGELOG unless
  they prefer otherwise.

## Supported versions

| Version | Security fixes |
|---|---|
| `0.1.x` (current) | yes — the only released line |

There are no long-term-support branches at this time.
