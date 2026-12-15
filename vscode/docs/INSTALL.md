# Installation

## From a VSIX package

```bash
code --install-extension pooria-language-support.vsix
```

Or in VS Code: **Extensions → ⋯ → Install from VSIX…** and pick the file.

The package bundles everything it needs (compiled extension, grammar,
snippets, bundled stdlib sources). It does **not** bundle the `por`
compiler — see below.

## The `por` compiler

POORIA diagnostics and the run/build/dis commands execute the real compiler.

1. Build it from the repository root: `make` (produces `./por`).
2. Either
   - put it on `PATH` (`sudo cp por /usr/local/bin/` or add the repo root to
     `PATH`), or
   - set **POORIA › Compiler: Path** to the absolute path of the binary
     (VS Code Settings, or the **POORIA: Select Compiler Executable**
     command), or
   - place `por` in the workspace root — it is discovered automatically.

Without a compiler the extension still provides highlighting, completion,
navigation, formatting and lexer diagnostics; compiler diagnostics are
disabled with a one-time warning.

## Building the extension from source

```bash
cd vscode
npm install
npm test          # gen-stdlib + compile + full test suite
npm run package   # produces pooria-language-support.vsix
```

See [DEVELOPMENT.md](DEVELOPMENT.md) for details.
