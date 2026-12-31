# Configuration

All settings are under the `pooria.` namespace (File → Settings → search
`pooria`).

## Compiler

| Setting | Default | Meaning |
| --- | --- | --- |
| `pooria.compiler.path` | `""` | Absolute path of the `por` executable. Empty = search the workspace root, then `PATH` (`por.exe` on Windows). The result is verified with `por version` (must print `pooria <x.y.z>`). |

Resolution order (first match wins):

1. `pooria.compiler.path` (your explicit choice)
2. `<workspace root>/por` (or `por.exe` on Windows)
3. `por` on `PATH`

Every change is re-verified and shown in the status bar, e.g.
`por 0.1.0` or `por not found`.

## Diagnostics

| Setting | Default | Meaning |
| --- | --- | --- |
| `pooria.check.onSave` | `true` | Run `por check` when a `.pooria` file is saved |
| `pooria.check.onType` | `true` | Run `por check` while typing (debounced) |
| `pooria.check.debounceMs` | `1000` | Quiet period before an on-type check starts |
| `pooria.check.timeoutMs` | `10000` | Kill a `por check` that runs longer than this |

On-type checks write a temporary `.pooria-check-*.pooria` file **next to the edited
file** (so relative `use` imports resolve), map the reported paths back to
your file, and delete it afterwards. A new check cancels the in-flight one;
results from superseded checks are never published.

## Formatting

| Setting | Default | Meaning |
| --- | --- | --- |
| `pooria.format.enabled` | `true` | Enable Format Document (`Shift+Alt+F`) |
| `pooria.format.indentSize` | `2` | Spaces per indentation level |

The formatter is deterministic and token-preserving: it re-indents lines and
normalizes blank lines/trailing space, but never changes tokens — strings
(multi-line included), comments and semantics are untouched.

## Language server

| Setting | Default | Meaning |
| --- | --- | --- |
| `pooria.trace.server` | `off` | Trace LSP traffic to the **POORIA** Output channel (`off` / `messages` / `verbose`) |
