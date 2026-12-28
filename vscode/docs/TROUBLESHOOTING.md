# Troubleshooting

## "POORIA: compiler `por` not found"

Diagnostics from the compiler are disabled; you still get lexer diagnostics.

- Run `por version` in a terminal — it must print `pooria <version>`.
- Use **POORIA: Select Compiler Executable**, or set `pooria.compiler.path`
  to the absolute path of the binary you built (`make` at the repo root).
- If the binary is in the workspace root, reload the window — it is picked
  up automatically.
- Check **View → Output → POORIA** — the channel logs which path was chosen
  and from where (`config`, `workspace` or `PATH`).

## Diagnostics do not appear while typing

- `pooria.check.onType` must be `true`; checks are debounced by
  `pooria.check.debounceMs` (default 1 s) — pause typing briefly.
- Save the file (`pooria.check.onSave`) to force a check.
- **Restart Language Server** from the command palette if the server seems
  stuck; then check the Output channel for errors.

## A file with a relative `use` reports "cannot load module"

- The import is resolved relative to the **importing file** (`use "helpers".`
  looks for `helpers.pooria` next to it; `use "sub/tools".` is relative too).
- On-type checks run from a temporary copy in the same directory precisely so
  this works — if you see failures only for `use`, confirm the sibling file
  exists and that its own imports resolve.

## Completions do not show stdlib members

- You must `use Math.` first (spec §8: imports are required before use).
- Then `Math.` (dot included) offers `sqrt`, `abs`, … with signatures.
- Bare names are only offered where the language allows them (keywords,
  prelude, visible locals, imported record types).

## Formatting did nothing / looks wrong

- `pooria.format.enabled` must be `true`.
- The formatter only re-indents and normalizes whitespace — it never rewrites
  expressions. If a construct looks wrongly indented, check whether the file
  has unbalanced `end`/`then`/`do` (the formatter trusts your block structure).

## The language server fails to start

- **View → Output → POORIA** for server logs; set `pooria.trace.server` to
  `verbose` for full LSP traffic.
- **POORIA: Restart Language Server**.
- Ensure `out/server/server.js` exists (it does in a packaged VSIX; when
  developing from source run `npm run compile`).

## Renaming a stdlib or prelude function does nothing

That is intentional: `print`, `Math.sqrt`, … are not yours to rename. Rename
works for symbols declared in your workspace.

## Windows notes

- The extension looks for `por.exe` then `por` in the workspace root and on
  `PATH`, and spawns it without a shell (arguments are passed as an array).
- If SmartScreen or your AV blocks the binary, allow it — the extension never
  downloads or executes anything else.
