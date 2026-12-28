# Feature status (0.1.0)

Honest per-feature checklist. Evidence refers to the automated suite
(`cd vscode && npm test` → **89 passing, 0 failing** at the time of this
release) or to explicitly named manual/out-of-environment checks.

Legend: **Complete** — implemented and covered by automated tests ·
**Partial** — implemented, but coverage or environment limits noted ·
**Not implemented** — deliberately absent ·
**Blocked by Compiler** — needs compiler/VM work first (see
[COMPILER_CHANGES.md](COMPILER_CHANGES.md)).

## Editing & language surface

| Feature | Status | Evidence |
| --- | --- | --- |
| Language configuration (comments `#`, brackets, auto-closing, word pattern, folding markers) | Complete | `language-configuration.json` + `package.json` contributes |
| Indentation rules for `function/then/do/else/rescue/end` | Complete | `indentationRules` in language-configuration.json |
| TextMate grammar (32 keywords, types, strings incl. multi-line, hex/dec/float numbers, comments, prelude calls, invalid `=`, accessor vs terminator `.`) | Complete | 12 grammar tests (`grammar.test.ts`, real oniguruma tokenization) |
| Snippets (let/fix/function/record/if/else-if/while/for/attempt/use/list/map/closure/print/raise/main — 23) | Complete | every snippet substituted and compiled with `por check` (`snippets.test.ts`) |
| Formatter (deterministic, token-preserving, idempotent, configurable indent) | Complete | 9 formatter tests incl. token-stream equality and multi-line string protection |
| Semantic tokens (functions, params, types, members, loop vars, prelude, constants, modules) | Complete | LSP test asserts non-empty delta-encoded data |

## Diagnostics

| Feature | Status | Evidence |
| --- | --- | --- |
| Real `por check` diagnostics (path/line/col/severity parsed from actual output) | Complete | compiler integration tests + LSP test asserts message/range/severity/source for a broken file |
| Check on save | Complete | `pooria.check.onSave`; LSP flow covers the same code path |
| Check on type (debounced, cancellable, stale results cleared) | Complete | debounce/cancel/stale logic in `server.ts`; LSP test observes debounced publishes; supersede path implemented (see note 1) |
| Temp file next to the edited file (relative `use` resolves), path remap, cleanup | Complete | fixture multi-file program compiles through the on-type path (LSP test) |
| Lexer diagnostics when no compiler is configured | Complete | LSP test disables the compiler, opens `= …`, asserts `source:pooria` lexer message |
| Warnings | Not applicable | the 0.1 compiler emits only `error` (verified: `diags_print` hardcodes `error`) |

## Language server

| Feature | Status | Evidence |
| --- | --- | --- |
| Completion: `use ` module names (stdlib + workspace files) | Complete | LSP test |
| Completion: `Qualifier.` members with signatures/docs | Complete | LSP test (`Math.` → `sqrt`) |
| Completion: keywords / prelude / built-in types / visible symbols / imported record types / `as ` types | Complete | LSP test |
| Completion: file-module members are offered only qualified (`helpers.`) — bare functions are invalid per spec §8 | Complete | qualifier branch test + spec alignment |
| Hover (user functions with doc comments, prelude, stdlib) | Complete | LSP test asserts signature + doc comment |
| Go to definition — same file, cross-file (`helpers.triple`) | Complete | LSP test (target = helpers.pooria declaration line) |
| Go to definition — stdlib member → bundled `lib/*.pooria` | Complete | LSP test asserts `…/vscode/lib/Math.pooria` |
| References (cross-file, with declaration) | Complete | LSP test finds both helpers.pooria and main.pooria |
| Rename (user symbols, cross-file; prelude/stdlib refused) | Complete | LSP test renames `triple` in both files; prelude rename returns null |
| Document symbols (functions, records w/ fields, top-level lets) | Complete | LSP test |
| Workspace symbols (query across files) | Complete | LSP test (`triple`) |
| Signature help (stdlib + prelude; file-module members from index) | Complete | LSP test (`Math.sqrt`); file-module path unit-covered by index tests |
| Document highlights | Complete | LSP test |
| Code action: undefined stdlib name → add `use` **and** qualify (result compiles) | Complete | LSP test compiles the fixed program |
| Code action: undefined module qualifier → add `use "…"` (result compiles) | Complete | LSP test compiles the fixed program |
| Code action: unknown module → nearest-name suggestion (edit distance ≤ 2) | Partial | implemented in `server.ts`, no dedicated E2E test |
| Formatting via LSP | Complete | LSP test asserts exact formatted output |
| Incremental sync, cancellation of superseded checks | Complete | implemented; debounce observed in tests (note 1) |

## Compiler & commands

| Feature | Status | Evidence |
| --- | --- | --- |
| Compiler discovery (config → workspace root → `PATH`, `por.exe` on Windows, `por version` verified) | Complete | 3 locator tests |
| Safe process execution (argv array, no shell, timeout + SIGKILL, stdout/stderr caps, AbortSignal) | Complete | 9 process tests incl. metacharacter-filename test asserting no shell side effects |
| Real CLI: `version`, `check` (pass/fail/positions), `run`, `build -o`, `dis` | Complete | 7 CLI integration tests against the built `por` |
| Exit codes / stdout / stderr surfaced in Output channel | Complete | `runProcess` returns all three; client logs them (client UI not executable here — note 2) |
| Commands: Run / Check / Build / Disassemble | Partial | implementation complete, uses the unit-tested process layer; not clicked in a live VS Code (no VS Code host in this environment) |
| Command: Select Compiler (validated with `por version`, stored in settings) | Partial | as above |
| Command: New Project (creates `main.pooria` + `helpers.pooria`, verifies with real `por check`) | Partial | as above |
| Status bar + Output channel + Restart Server + Open Documentation | Partial | as above; server-side Output logging is exercised by the LSP tests |
| Activation (`onLanguage:pooria`), commands/settings contribution points | Partial | manifest validated by `vsce package`; runtime activation not executed here (note 2) |

## Workspace & packaging

| Feature | Status | Evidence |
| --- | --- | --- |
| Workspace scan of `.pooria` files, cross-file index | Complete | index tests + cross-file LSP tests |
| Project convention documented (no manifest invented) | Complete | README "Project convention"; spec §3/§8 based |
| Bundled stdlib catalog freshness (matches `lib/*.pooria`) | Complete | stdlib tests: file list, symbol presence, docs, bundled copies |
| VSIX packaging (`pooria-language-support.vsix`) | Complete | `vsce package` succeeds; archive contents validated (note 3) |
| Windows execution (`por.exe`, no shell, `windowsHide`) | Partial | code paths implemented and reviewed; no Windows host available to execute |

## Not implemented / blocked

| Feature | Status | Why |
| --- | --- | --- |
| Debugger (breakpoints, stepping, variables) | **Blocked by Compiler** | POORIA 0.1's VM exposes no pause/breakpoint/step/inspection API (spec §10 reserves the debugger). A fake DAP server would be dishonest — see [COMPILER_CHANGES.md](COMPILER_CHANGES.md). |
| Inlay hints / type hover from inferred types | Not implemented | would duplicate the analyzer's partial inference; not required for 0.1 |
| `por fmt` integration | Not applicable | the CLI has no `fmt` (ROADMAP); the extension ships its own deterministic formatter |
| `por test` / `por pkg` / `por dbg` | Not applicable | reserved verbs in the CLI ("not available in this release") |

## Notes

1. **Cancellation** is implemented with `AbortController` per document: a new
   check aborts the in-flight `por` process and its result is discarded
   (`ac.signal.aborted` guard). The suite exercises the debounce path on every
   LSP diagnostics test; a dedicated "abort changes the outcome" test is not
   present.
2. **No VS Code host** is available in this build environment (and downloads
   are not permitted), so client-side activation and command execution could
   not be run inside a real VS Code instance. The client code compiles under
   `tsc --noEmit`, its process layer is fully unit-tested, and the packaged
   VSIX contains the compiled client.
3. **VSIX validation**: `unzip -l` listing checked for `extension/package.json`,
   `extension/out/{client,server}/*.js`, grammar, snippets, icon, license and
   bundled `lib/*.pooria`; JSON of `package.json` re-parsed from the archive.
   `code --install-extension` could not be run (no VS Code CLI in this
   environment).
