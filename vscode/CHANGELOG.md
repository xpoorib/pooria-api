# Changelog

## 0.1.0 — 2026-12-13

First release of the POORIA language extension.

### Language

- TextMate grammar: 32 keywords (spec §2.4), built-in types, strings
  (incl. multi-line and escapes), decimal/hex/exponent numbers with the
  dual-dot rule, `#` comments, prelude calls, statement terminator vs member
  accessor, invalid `=` flagged.
- Language configuration: `#` comments, brackets, auto-closing quotes,
  indentation rules for `function/then/do/else/rescue/end`, folding markers.
- 23 snippets (declarations, control flow, records, loops, error handling,
  imports, list/map, closure, boilerplate) — **every snippet compiles with
  `por check`** in the test suite.
- Deterministic lexer-driven formatter: idempotent, token-preserving
  (strings/comments untouched), configurable indent size.

### Language server (LSP)

- Diagnostics from the **real `por check`**: exact path/line/column/severity;
  on save and debounced on type; superseded checks cancelled; stale results
  cleared; temporary check file written next to the edited file so relative
  `use` imports resolve; lexer-only diagnostics when no compiler is found.
- Context-aware completion: `use ` module names, `Qualifier.` members with
  signatures, `as ` types, keywords/prelude/built-ins/visible symbols,
  imported record types.
- Hover with signatures and doc comments (workspace, prelude, stdlib).
- Go to definition (workspace files; stdlib jumps into the bundled
  `lib/*.pooria` sources), references, rename (user symbols only; prelude and
  stdlib protected), document & workspace symbols, document highlights.
- Signature help, semantic tokens, document formatting.
- Quick fixes: add the missing `use` **and** qualify the name so the result
  actually compiles (stdlib and workspace modules); unknown-module
  nearest-name suggestions.

### Commands & UX

- Run / Check / Build / Disassemble the active file through the real CLI.
- Select Compiler Executable (verified with `por version`), New Project
  (creates `main.pooria` + `helpers.pooria`, verified with `por check`),
  Open Documentation, Restart Language Server, Show Output.
- Status bar showing the resolved compiler; **POORIA** Output channel logs
  every compiler invocation and its exit code.

### Tooling

- Compiler discovery: settings path → workspace root (`por`/`por.exe`) →
  `PATH`, always verified with `por version`.
- argv-safe process layer (no shell), timeouts with SIGKILL, output caps,
  AbortSignal cancellation.
- Standard-library catalog generated from `lib/*.pooria` (6 modules, 115
  symbols) with module header docs; test suite fails if it drifts.
- 89 automated tests: unit (lexer/analyzer/formatter/diagnostics/index),
  TextMate grammar, snippets compiled by the real compiler, full compiler
  integration, and a real LSP session against the spawned server process.

### Known limitations

- No debugger — POORIA 0.1's VM exposes no breakpoint/step/inspect API
  (see `docs/COMPILER_CHANGES.md`). Not faked.
- Client-side command execution and activation are not exercised in a live
  VS Code host in this environment (no VS Code available); see
  `docs/FEATURE_STATUS.md` notes.
- Windows execution paths are implemented (`por.exe`, shell-free spawn) but
  were not executed on a Windows host here.
