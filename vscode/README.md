# POORIA Language Support for VS Code

Language support for [POORIA](../spec/POORIA.md) — syntax highlighting,
completion, navigation, diagnostics from the real `por` compiler, formatting,
snippets and project commands.

> **Status: 0.1.0 (first release).** Everything below is honest about what is
> implemented and what is not. See [docs/FEATURE_STATUS.md](docs/FEATURE_STATUS.md)
> for the per-feature checklist with test evidence, and
> [docs/COMPILER_CHANGES.md](docs/COMPILER_CHANGES.md) for the compiler work
> some features wait on.

## What you get

| Area | Details |
| --- | --- |
| Syntax highlighting | Full TextMate grammar (keywords, types, strings incl. multi-line, numbers, comments, `.` terminator vs member access, invalid `=`) |
| Diagnostics | Real `por check` output — exact path/line/column/severity — on save and (debounced) while typing; superseded checks are cancelled; stale results are cleared |
| Lexer diagnostics | When no compiler is configured, invalid tokens (e.g. `=`) are still reported |
| Completion | Context-aware: after `use `, after `Module.`, after `as `, keywords/prelude/built-ins and visible symbols — backed by the shared analyzer, never invented |
| Navigation | Go to definition (workspace files + bundled stdlib sources), references, rename (user symbols only), document & workspace symbols, document highlights |
| Hover / signature help | Signatures and doc comments for your functions, the prelude and all 15 stdlib modules |
| Code actions | "Add `use …` and qualify" quick fixes for undefined stdlib/workspace names; unknown-module spelling suggestions |
| Formatting | Deterministic, lexer-driven formatter — never touches string contents or comments, preserves the token stream (semantics cannot change) |
| Snippets | 23 snippets, every one validated by `por check` |
| Commands | `run` / `check` / `build` / `dis` / select compiler / new project / documentation / restart server / show output |
| Status bar | Shows the resolved compiler (`por 0.1.0`) or a warning; click to change it |

**Not implemented (on purpose):** a debugger — POORIA 0.1 has no VM API for
breakpoints/stepping/inspection, and this extension will not fake a debug
experience. See [docs/COMPILER_CHANGES.md](docs/COMPILER_CHANGES.md).

## Install

See [docs/INSTALL.md](docs/INSTALL.md). Short version:

```bash
code --install-extension pooria-language-support.vsix
```

The extension needs the `por` compiler on `PATH`, or a configured path
([docs/CONFIGURATION.md](docs/CONFIGURATION.md)). Without it you still get
highlighting, navigation, formatting and lexer diagnostics.

## Commands (Command Palette → "POORIA")

| Command | What it does |
| --- | --- |
| `POORIA: Run File` | `por run <file>` (saves first) |
| `POORIA: Check File` | `por check <file>` — notifications on success, Output on failure |
| `POORIA: Build File` | `por build <file> -o <file>.pbc` |
| `POORIA: Disassemble File` | `por dis <file>` |
| `POORIA: Select Compiler Executable` | Pick a `por` binary (validated with `por version`), stored in settings |
| `POORIA: New Project` | Creates `main.pooria` + `helpers.pooria` and verifies them with the real compiler |
| `POORIA: Open Documentation` | Opens the POORIA spec on GitHub |
| `POORIA: Restart Language Server` | Restarts the LSP server |
| `POORIA: Show Output` | Opens the **POORIA** Output channel (all compiler invocations are logged there) |

## Project convention

POORIA 0.1 has **no manifest file** — this extension does not invent one.
The convention (from the spec) is:

- a project is a folder of `.pooria` files; `main.pooria` is the usual entry point;
- modules are imported with `use "relative/path".` (sibling or relative,
  `.pooria` optional) and standard-library modules with `use Math.`;
- imported members are used **qualified**: `helpers.triple(4)`, `Math.sqrt(2.0)`
  (spec §8, rule 3). Bare record type names (`Point { … }`) also work.

The workspace is scanned on start; every `.pooria` file participates in
cross-file navigation and completion.

## Security & privacy

- All analysis is local. The extension never downloads anything, never
  executes anything but the `por` binary you configured (or found on `PATH`),
  and invokes it with an argument vector — never a shell string.
- Compiler output is parsed and displayed; environment variables are never
  forwarded into output beyond what the child process inherits by default.

## Documentation

- [docs/INSTALL.md](docs/INSTALL.md) — install from VSIX or source
- [docs/CONFIGURATION.md](docs/CONFIGURATION.md) — compiler path & settings
- [docs/TROUBLESHOOTING.md](docs/TROBLESHOOTING.md) — common problems
- [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) — build, test, release
- [docs/FEATURE_STATUS.md](docs/FEATURE_STATUS.md) — full feature checklist with evidence
- [docs/COMPILER_CHANGES.md](docs/COMPILER_CHANGES.md) — compiler work required for blocked features

## License

MIT — see [LICENSE](LICENSE).
