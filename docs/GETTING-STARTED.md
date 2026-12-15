# Getting started with POORIA

This guide walks from a fresh checkout to running, testing and packaging a
real POORIA program. Every code block below was compiled and executed with
the `por` binary in this repository.

## 1. Install / build

Requirements: a C11 compiler (`gcc` — Clang also builds the compiler),
`make`, `python3` (only to regenerate the embedded standard library when
`lib/*.por` changes). The vendored SQLite and Mbed TLS sources are
included, so there are no external library dependencies.

```sh
git clone https://github.com/xpoorib/pooria-language
cd pooria-language
make            # builds ./por (about 10 MB, single binary)
./por version   # -> pooria 0.1.0
```

On Windows use an MSYS2 **UCRT64** shell (`pacman -S mingw-w64-ucrt-x86_64-gcc
make python`), then the same `make` produces `por.exe`. `make test` runs the
bundled suites; `make distclean` removes build outputs.

## 2. Hello, POORIA

```pooria
print("Hello, POORIA!").
```

```sh
./por run hello.por
# Hello, POORIA!
```

Every statement is an English-like sentence ending with a period. Blocks
open with `then` or `do` and close with `end`. There is no `=` operator:
declare with `let … be …` and change with `set … to …`.

## 3. Values, functions, loops

```pooria
let name be "world".
let n be 3.

function greet(who as Text, times as Int) as Text
  let out be "".
  for i from 1 to times do
    set out to out + "Hello, " + who + "! ".
  end
  return out.
end

print(greet(name, n)).
# Hello, world! Hello, world! Hello, world!
```

`for i from 1 to n` is inclusive. `for x in xs` iterates a list or map.
The prelude exposes exactly eight names: `print input len type_of to_text
to_int to_num assert` (`spec/POORIA.md` §7.1). `assert(cond, msg)` is a
no-op when `cond` is true and otherwise raises an `"assertion"` error —
that is what `por test` catches.

## 4. Records, lists, maps

```pooria
type Point {
  x as Int,
  y as Int
}

let p be Point { x: 3, y: 4 }.
print(p.x + p.y).          # 7

let m be {"a": 1, "b": 2}.
print(m["a"]).             # 1
```

Record types are closed; record fields may be updated with `set`.
Lists and maps are generic (`List[T]`, `Map[K, V]`) and mutable.

## 5. Modules and the standard library

```pooria
use Strings.

let parts be Strings.split("a,b,c", ",").
print(len(parts)).            # 3
print(Strings.upper("hello")).  # HELLO
print(Strings.join(parts, "-")).  # a-b-c
```

Core modules: `Math`, `Strings`, `Collections`, `IO`, `Files`, `Time`.
Ecosystem modules (also embedded in the compiler, see `docs/STDLIB.md`):
`Crypto`, `JSON`, `Database`, `Network`, `Web`, `System`, `Async`, `UI`,
and the `App` application framework (`docs/FRAMEWORK.md`).

## 6. Errors

```pooria
function divide(a as Int, b as Int) as Int
  if b == 0 then
    raise "cannot divide by zero".
  end
  return a / b.
end

attempt
  print(divide(10, 2)).       # 5
  print(divide(1, 0)).
rescue e as Error
  print("caught: " + e.message).
end
# caught: cannot divide by zero
```

Errors are values of type `Error` with `kind` and `message`. `raise` accepts
an `Error` or a `Text` (which becomes an `"error"` kind).

## 7. A project: init, run, check, test

```sh
./por init my-app         # pooria.json, src/main.pooria, pooria.lock
cd my-app
../por dev                # run the project entry (rebuilds on change with --watch)
../por check src/main.pooria
```

Add a test file `src/math_test.por`:

```pooria
use Collections.

function add(a as Int, b as Int) as Int
  return a + b.
end

assert(add(2, 2) == 4, "2 + 2").
assert(len([1, 2, 3]) == 3, "list length").
```

```sh
../por test .             # PASS  src/math_test.por
```

`por test` exits `0` when every test file passes, `1` on a failing test and
`2` on usage/compile errors. Use `-v` for per-test output and `--json` for
machine-readable results.

## 8. Dependencies

```sh
./por add hello@^1.0.0    # adds the dependency, updates pooria.lock
./por install             # sync everything in the lock (SHA-256 verified)
./por verify              # re-hash every installed file
./por remove hello
```

Installing never runs package scripts. Downloads are verified against the
SHA-256 in registry metadata and locked; see `docs/package-manager.md` and
`docs/package-security.md`.

## 9. Formatting and diagnostics

```sh
./por fmt my-app/src/main.pooria       # format in place (comments kept)
./por fmt --check my-app/src           # list files that would change (exit 1)
./por check my-app/src/main.pooria     # parse + type-check + verify
./por lint my-app/src                  # line length, trailing spaces, tabs
./por docs my-app/src -o docs/api      # extract # doc comments to Markdown
./por doctor                           # toolchain + extension capabilities
```

## 10. Bytecode

```sh
./por build hello.por -o hello.pbc     # compile to verified bytecode
./por run hello.pbc                    # execute (re-verified on load)
./por dis hello.pbc                    # disassemble
```

Bytecode carries a magic header, version, length, CRC-32 and is checked by
the structural + control-flow + stack-discipline verifier before any
instruction runs. Files are portable across machines with the same bytecode
version (`POR_PBC_VERSION`).

## 11. Troubleshooting

| Symptom | Cause / fix |
|---|---|
| `error: expected '.'` | every statement ends with a period, including the last line of a block. |
| `error: cannot assign with '='` | POORIA has no `=`; use `let x be v.` or `set x to v.`. |
| `module 'X' has no member 'y'` | check the name spelling; `por docs X` lists the public API. |
| `undefined name 'foo'` inside a function | forward references to functions defined later work at top level, but a closure created before the definition needs the helper defined earlier. |
| `por: cannot read 'x'` | unknown command or missing file — run `por help`. |
| `not available in this release` (exit 2) | honest stubs: `por lsp`, `por dbg`, `por pkg`. |
| `make` warns about `python3` | install Python 3 (only used to re-embed `lib/*.por`). |

## 12. Where to go next

- `spec/POORIA.md` — the normative language definition.
- `docs/STDLIB.md` — standard library and ecosystem module API reference.
- `docs/FRAMEWORK.md` — build an HTTP API with the `App` framework.
- `docs/SDK.md` — every `por` command and exit code.
- `docs/CONTRIBUTING.md` — build, test and change rules.
- `examples/` — runnable programs (all checked by `tests/examples.sh`).
