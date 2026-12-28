# Development

## Layout

```
vscode/
├── package.json            # extension manifest (commands, settings, grammar)
├── language-configuration.json
├── syntaxes/pooria.tmLanguage.json
├── snippets/pooria.json    # every snippet is compile-tested
├── media/icon.png
├── lib/*.pooria               # bundled stdlib copies (jump-to-definition target)
├── scripts/gen-stdlib.mjs  # regenerates src/shared/stdlib.json from ../../lib
├── src/
│   ├── shared/             # code shared by client & server (also unit-tested)
│   │   ├── lexer.ts        # mirrors src/lexer.c rules (spec §2)
│   │   ├── analyzer.ts     # token-walk analyzer: scopes, symbols, occurrences
│   │   ├── workspaceIndex.ts  # file scan, import resolution, stdlib catalog
│   │   ├── compiler.ts     # locate + spawn `por` (argv-safe, timeout, cancel)
│   │   ├── diagnostics.ts  # parses `path:line:col: error: msg` output
│   │   ├── formatter.ts    # deterministic, token-preserving re-indenter
│   │   ├── semanticTokens.ts, prelude.ts, stdlib.json
│   │   └── …
│   ├── server/server.ts    # LSP server (vscode-languageserver)
│   ├── client/extension.ts # activation, commands, status bar, Output channel
│   └── test/               # mocha suite (unit + grammar + LSP + compiler)
└── out/                    # compiled JS (gitignored)
```

## Commands

```bash
npm install
npm run gen:stdlib   # tsc shared + rebuild stdlib.json from ../../lib
npm run compile      # tsc (client + server + tests)
npm test             # pretest (gen:stdlib + compile) then mocha
npm run package      # vsce → pooria-language-support.vsix
```

`npm test` runs **89 tests**: lexer, analyzer, workspace index, formatter,
TextMate grammar (via `vscode-textmate` + `oniguruma`), diagnostics parsing,
stdlib catalog freshness, snippets (each compiled with the real `por`), full
compiler integration against `../../por`, and a real LSP session — the server
process is spawned and spoken to over JSON-RPC (initialize → diagnostics →
completion → hover → definition → references → rename → symbols → signature
help → highlights → semantic tokens → formatting → quick fixes).

## Rules of the road

- **Never invent language behavior.** `spec/POORIA.md` and the actual `por`
  CLI output are the sources of truth. If the compiler and the spec disagree,
  file it — do not paper over it in the extension.
- **Never simulate compiler results.** Diagnostics come from `por check`
  only; when no compiler exists, say so and fall back to lexer diagnostics.
- Keep `src/shared` the single analysis implementation used by both the
  server and the tests — no second, divergent parser.
- After changing `src/shared`, run `npm test`; after changing `lib/*.pooria`,
  run `npm run gen:stdlib` (the stdlib test fails if the catalog drifts).
- The bundled `lib/*.pooria` copies are refreshed by `gen-stdlib` from the
  repository's `lib/` directory.

## Releasing

1. Bump `version` in `package.json` and add a `CHANGELOG.md` entry.
2. `npm test` — must be green.
3. `npm run package` — produces `pooria-language-support.vsix`.
4. Validate the archive: `unzip -l pooria-language-support.vsix` must contain
   `extension/package.json`, `extension/out/client/extension.js`,
   `extension/out/server/server.js`, `extension/syntaxes/…`,
   `extension/lib/*.pooria`.
5. `code --install-extension pooria-language-support.vsix` on a machine with
   the VS Code CLI, open a `.pooria` file, and smoke-test run/check.
