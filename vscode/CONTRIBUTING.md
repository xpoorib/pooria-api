# Contributing

Thanks for helping with the POORIA VS Code extension.

## Ground rules

1. **The spec and the compiler are the source of truth.** Never invent a
   language feature; if `spec/POORIA.md` and `por` disagree, report it
   instead of encoding a guess.
2. **Never simulate compiler results.** Diagnostics come from running `por`;
   missing-compiler fallbacks are lexer-only and clearly marked.
3. **Never fabricate test results.** Only claim what `npm test` actually
   ran. Keep the suite green.
4. Keep analysis logic in `src/shared/` so the server and the tests exercise
   the same code.

## Getting started

```bash
cd vscode
npm install
npm test
```

You need a built compiler at the repository root (`make`) — the compiler
integration, snippet and stdlib tests use it.

## Making changes

- Language/analyzer changes: extend the matching test first
  (`src/test/lexer.test.ts`, `analyzer.test.ts`, …).
- Grammar changes: adjust `syntaxes/pooria.tmLanguage.json` and its tests in
  `grammar.test.ts`.
- Stdlib changes: edit `lib/*.pooria` in the repo, then `npm run gen:stdlib`.
- LSP behavior: `src/server/server.ts` + the end-to-end tests in
  `lsp.test.ts` (they spawn the real server).

## Pull requests

- One concern per PR; describe the user-visible effect.
- Include test coverage for fixes and features.
- Update `CHANGELOG.md` and, if a status changed,
  `docs/FEATURE_STATUS.md`.
- Package (`npm run package`) only after `npm test` is green.

## Reporting issues

Include: extension version, `por version` output, the **PORIA** Output
channel log (set `pooria.trace.server` to `verbose` if relevant), and a
minimal `.pooria` file that reproduces the problem.
