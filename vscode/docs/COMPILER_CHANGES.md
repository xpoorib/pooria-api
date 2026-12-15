# Compiler work required for blocked features

This file separates **compiler-repository changes** (in `src/`, `spec/`,
`lib/`) from **extension-only changes** (everything under `vscode/`). Nothing
here is implemented by this extension; these are the concrete upstream
additions some features need.

## 1. Debugger (DAP) — Blocked by Compiler

The extension deliberately ships **no debugger**. POORIA 0.1's VM
(`src/vm*.c`) has no API for:

- **pausing execution** at a bytecode address (breakpoint insertion),
- **single-stepping** (line ↔ bytecode address mapping),
- **inspecting** frames, locals, upvalues and the operand stack while paused,
- **resume / stop** control from outside the process.

Required compiler work (roughly, in dependency order):

1. A debug build mode of the VM with a pause/resume loop and safe points.
2. Breakpoint tables keyed by *(file, line)* → bytecode offset, with the
   compiler emitting a reliable line table (partially exists for diagnostics).
3. An inspection API: enumerate frames, read/write locals by slot name,
   read upvalues, dump the stack.
4. A transport protocol (e.g. Debug Adapter Protocol over stdio) exposed via
   something like `por dbg <file>` — **spec §10 reserves the debugger**, so
   this belongs to a future release, not 0.1.

Until then this extension will not register a `debuggers` contribution point.

## 2. Warning-level diagnostics — Partially blocked

`diags_print` in `src/common.c` hardcodes the severity word `error`; the CLI
never emits warnings. The extension parses whatever the compiler prints and
maps `warning` → `DiagnosticSeverity.Warning` if it ever appears, but no
warning can be produced today. Adding warnings (unused variables, dead code,
…) is compiler work.

## 3. Machine-readable diagnostics (optional)

The current `path:line:col: error: message` format on stderr is parsed
reliably (including paths with spaces/colons). A future `por check --json`
would remove ambiguity for multi-file projects (which file each diagnostic
belongs to is inferred by remapping the temp-file prefix today).

## 4. Things that look blocked but are NOT (extension-only)

| Concern | Resolution |
| --- | --- |
| Formatter | The CLI has no `fmt` (ROADMAP) — the extension ships its own deterministic, token-preserving formatter (extension-only). |
| LSP server | spec §10 reserves "the language server" for future versions of the *language toolchain*; this extension provides an editor-side LSP without claiming a `por lsp` verb exists. |
| Anonymous functions | Spec'd (`function (…) … end` in expression position) and supported by the compiler — the extension's closure snippet compiles (verified by the snippet test). |
| Multi-file projects | Work today: `use "relative".` + qualified `Name.member` (spec §8). No manifest exists or is invented. |

## 5. Extension-only follow-ups (no compiler dependency)

- E2E test of unknown-module spelling suggestion (implemented, untested).
- A dedicated automated test for the check-cancellation race.
- Optional: pull-model LSP configuration, call hierarchy, folding ranges.
