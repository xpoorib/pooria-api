# Build & test logs (0.1.0)

Real command output from the release build, 2026-12-13 (UTC). Commands are
run from the repository root unless noted.

## Compiler regression — `make test`

```
./tests/unit
unit: 165 checks, 0 failures
bash tests/integration.sh
integration: 24 passed, 0 failed
```

Exit code 0. (The compiler sources were not changed by the extension work;
this run confirms no regression.)

## Extension suite — `cd vscode && npm test`

`pretest` runs `npm run gen:stdlib && npm run compile`
(tsc clean, stdlib catalog regenerated: **6 modules, 115 symbols**), then
mocha:

```
  89 passing (6s)
```

0 failing. Coverage groups: analyzer (11), workspace index (2), compiler
integration vs the real `por` (12), diagnostics parsing (5), formatter (9),
TextMate grammar (12), lexer (8), language server end-to-end (22),
snippets (2), stdlib catalog (6).

Selected green LSP cases (server process spawned over JSON-RPC):

```
✔ publishes real compiler diagnostics for a broken file
✔ clears diagnostics when the document is fixed
✔ reports no errors for a valid multi-file program
✔ falls back to lexer diagnostics when no compiler is configured
✔ completes modules after `use `
✔ completes module members after `Qualifier.`
✔ hovers a function with its signature and doc
✔ goes to definition across files
✔ goes to definition for a stdlib member into the bundled library
✔ finds references across files
✔ renames a symbol across files
✔ refuses to rename prelude functions
✔ provides signature help at a call site
✔ produces semantic tokens
✔ formats a document
✔ provides quickfix: add missing use for a stdlib function
✔ provides quickfix: add missing use for a workspace module qualifier
```

## Packaging — `cd vscode && npx @vscode/vsce package`

```
 WARNING  This extension consists of 419 files, out of which 206 are
          JavaScript files. … bundle your extension … (advisory)
 DONE  Packaged: /home/user/pooria-language/vscode/pooria-language-support-0.1.0.vsix
       (419 files, 599.68 KB)
```

## VSIX validation — python `zipfile` (both file names)

```
vscode/pooria-language-support-0.1.0.vsix: 419 entries, missing=[], leaks=[], size=614074
vscode/pooria-language-support.vsix:       419 entries, missing=[], leaks=[], size=614074
map files: []
VSIX VALIDATION OK
```

Checked: `extension/package.json` (parses; name `pooria-language-support`,
version `0.1.0`, publisher `pooria`, main `./out/client/extension.js`),
compiled client & server, `out/shared/stdlib.json`, grammar, snippets,
language configuration, icon, LICENSE, readme, all six bundled `lib/*.pooria`,
`extension.vsixmanifest`; no `out/test/`, no `src/`, no source maps.

`code --install-extension` could **not** be run: no VS Code CLI exists in
this environment (documented in `FEATURE_STATUS.md` note 3).
