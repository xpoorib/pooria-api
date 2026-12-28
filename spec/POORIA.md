# The POORIA Language Specification — Version 0.1.0

POORIA is a general-purpose, statically-typed programming language with an
English-sentence surface syntax. Every statement is a sentence that ends with
a period. Blocks are opened with intro words (`then`, `do`) and closed with
`end`. There is no `=` operator anywhere in the language: values are given
with `be`, and changed with `set ... to ...`.

This document is the normative specification for POORIA 0.1.

---

## 1. Design identity

| Decision | Choice |
|---|---|
| Statement terminator | `.` (full stop) — statements read as sentences |
| Block delimiters | intro word (`then` / `do`) ... `end` — no braces for code, no indentation rules |
| Assignment | `set x to 10.` — there is no `=` operator |
| Declaration | `let x be 10.` / constant `fix PI be 3.14.` |
| Comments | `#` to end of line |
| Namespacing | `Module.member` (a `.` directly before an identifier) |
| Module import | `use Math.` |
| Logic words | `and`, `or`, `not` |
| Types | named with `as`: `let n as Int be 3.` |
| Execution | compiled to custom bytecode (`.pbc`), executed by the POORIA VM |

### 1.1 Example program

```pooria
use Math.

fix LIMIT as Int be 100.

function fizzbuzz(n as Int) as Void
  for i from 1 to n do
    if i % 15 == 0 then
      print("FizzBuzz").
    else if i % 3 == 0 then
      print("Fizz").
    else if i % 5 == 0 then
      print("Buzz").
    else
      print(to_text(i)).
    end
  end
end

fizzbuzz(LIMIT).
```

---

## 2. Lexical structure

### 2.1 Source text

Source files are UTF-8 encoded, conventionally named `*.pooria`. Line endings
`\n` or `\r\n` are accepted. The reader tracks byte offset, line, and column
(1-based) for every token.

### 2.2 Whitespace and comments

Spaces, tabs, newlines and carriage returns separate tokens and are otherwise
ignored. A comment runs from `#` to the end of the line and is discarded.
There are no block comments in 0.1.

### 2.3 Identifiers

```
ident := (letter | "_") { letter | digit | "_" }
letter := "A".."Z" | "a".."z"
digit := "0".."9"
```

Identifiers are case-sensitive and may not be a reserved word.

### 2.4 Keywords

```
use      type     function native   as
let      fix      be       set      to
if       then     else     while    do
for      in       from     by
return   break    continue raise
attempt  rescue   end
and      or       not
true     false    nil
```

### 2.5 Literals

**Integers** — decimal with optional `_` separators, or `0x` hex:

```
42   1_000   0xFF   0xdead_beef
```

Integers are 64-bit signed (`Int`).

**Floats** — decimal point and/or exponent:

```
3.14   1_0.5   2e10   6.02e-23   1.5E+3
```

A `.` is part of a number only when it sits *between* digits (before) and a
digit follows it. `5.5` is one number; `5.` followed by space is the integer
`5` and a statement terminator. Floats are IEEE-754 binary64 (`Num`).

**Booleans** — `true`, `false` (type `Bool`).

**Nil** — `nil` (type `Nil`; see §5.6).

**Strings** — double-quoted, may span lines, escapes:

```
"hello"    "line\n"    "tab\there"    "quote: \""    "back\\slash"
```

Strings are immutable UTF-8 sequences (type `Text`).

### 2.6 Operators and punctuation

```
+  -  *  /  %            arithmetic
==  !=  <  <=  >  >=      comparison
(  )  [  ]  {  }          grouping, indexing, literals
,  :                      separators
.                         statement terminator, OR member access
```

**The dual role of `.`.** The lexer uses two characters of lookahead:

* `.` immediately followed by a letter or `_`  → **member access** (`p.x`, `Math.sqrt`).
* `.` immediately followed by a digit, *and* the previous token can end a
  number → continues a float literal (`5.5`).
* anything else → **statement terminator** (`set x to 5.`).

So `a.b` is member access, `a. b` ends the statement, and `5.5` is a float
while `5 .` is an integer followed by a full stop.

---

## 3. Program structure

```
program   := { item }
item      := use_stmt | type_decl | func_decl | stmt
use_stmt  := "use" ( IDENT | STRING ) "."
```

A program is a sequence of items. `use` imports a module (§8). A module's
items execute top-to-bottom exactly once at program start, in dependency
order.

---

## 4. Declarations

### 4.1 Variables

```
let_decl := "let" IDENT [ "as" type ] "be" expr "."
fix_decl := "fix" IDENT [ "as" type ] "be" expr "."
set_stmt := "set" lvalue "to" expr "."
lvalue   := IDENT | postfix_index | postfix_field
```

* `let` introduces a mutable binding. Re-executing the same `let` (e.g. in a
  loop) creates a *fresh* binding each time.
* `fix` introduces an immutable binding; assigning to it is a compile error.
* `set` assigns to an existing binding, an index (`set a[0] to 9.`), or a
  record field (`set p.x to 9.`). Assigning to an undeclared name is a
  compile error.

```pooria
let counter as Int be 0.
set counter to counter + 1.
fix NAME as Text = "nobody"   # INVALID — no `=`; use `be`
```

### 4.2 Functions

```
func_decl := "function" IDENT "(" [ params ] ")" [ "as" type ] block "end"
params    := param { "," param }
param     := IDENT "as" type
```

Functions are first-class values; a `function ... end` expression with no
name is an anonymous function (closure):

```pooria
function add(a as Int, b as Int) as Int
  return a + b.
end

let double be function(x as Int) as Int
  return x * 2.
end.
```

A function without `as <type>` returns `Void`. `return.` returns nothing.
Falling off the end of a `Void` function returns implicitly; falling off a
non-`Void` function is a compile error.

Calling: `f(a, b)`. Argument count and types are checked at compile time.

Top-level function **signatures are hoisted**: named functions in a
module are visible to each other regardless of declaration order, so
mutual recursion and forward calls work. Execution stays
top-to-bottom — the closure is created when its declaration line runs,
so *calling* a function before that line has executed raises a runtime
error. Signatures may only mention record types declared earlier in the
module (and `use`d modules declared earlier); bodies follow the usual
scope rules (§5.7).

### 4.3 Record types

```
type_decl := "type" IDENT "{" [ field { "," field } ] "}"
field     := IDENT "as" type
```

```pooria
type Point { x as Int, y as Int }

let origin be Point { x: 0, y: 0 }.
set origin.y to 3.
```

Records are mutable reference values. `==` on records compares identity.
Field access `e.name` is checked against the declared field list.

### 4.4 Native functions

```
native_decl := "native" IDENT "(" [ params ] ")" [ "as" type ] "."
```

Declares a function implemented by the POORIA runtime itself (for example
`native sqrt(x as Num) as Num.` inside the Math module). Native declarations
have no body; the name must be provided by the VM's native registry or the
program fails to load.

---

## 5. Type system

### 5.1 Types

| Type | Meaning |
|---|---|
| `Int` | 64-bit signed integer |
| `Num` | IEEE-754 binary64 float |
| `Bool` | `true` / `false` |
| `Text` | immutable UTF-8 string |
| `Void` | result of a function that returns nothing |
| `Nil` | the type of `nil` |
| `Any` | accepts any value (top type) |
| `Func` | any function value |
| `Error` | runtime error object, with `message` and `kind` fields |
| `List[T]` | dynamic array of `T` |
| `Map[K, V]` | hash map from `K` to `V` |
| `M` | any declared record type `M`, or a module type |

```
type := "Int" | "Num" | "Bool" | "Text" | "Void" | "Nil"
      | "Any" | "Func" | "Error"
      | IDENT [ "[" type { "," type } "]" ]
```

### 5.2 Literal types

`42` is `Int`, `3.14` is `Num`, `"x"` is `Text`, `true` is `Bool`,
`nil` is `Nil`, `[1,2]` is `List[Int]`, `[]` is `List[Any]`,
`{"a": 1}` is `Map[Text, Int]`.

Element (and key/value) types of a literal **join**: equal types stay,
an `Int`/`Num` pair widens to `Num` (so `[1, 2.5]` is `List[Num]` and
is *not* assignable to `List[Int]`), and any other mix gives `Any`
(`[1, "s"]` is `List[Any]`).

### 5.3 Compatibility (`A accepts B`)

The checker accepts value of type `B` where `A` is required when:

1. `A == B`, or
2. `A == Any`, or `B == Any`, or `B == Nil` with `A == Any` — nil flows
   only into `Any` (a `let x as Text be nil.` is a compile error), or
3. `A` is `Num` and `B` is `Int` (widening), or
4. both are `List[·]` and their element types are compatible (covariant), or
5. both are `Map[·,·]` and key/element types are compatible, or
6. `A == Func` and `B` is a function type, or
7. `A == Error` and `B == Error`.

Everything else is a compile error. There are no implicit conversions other
than `Int → Num`.

Widening is materialized at runtime: the compiler emits an explicit
conversion wherever an `Int`-typed expression flows into a `Num`-typed
position (annotation, assignment, argument, return, record field), so
`Num`-typed slots hold `Num` values. Arithmetic and comparison operators
additionally coerce a mixed `Int`/`Num` pair that arrives through `Any`.

### 5.4 Inference

* `let x be e.` infers `e`'s type; an explicit `as T` annotation must be
  accepted by the compatibility rule.
* Every function parameter and every record field requires a declared type.
* The type of `e1 + e2` is the common type of the operands (`Int+Int→Int`,
  `Num+Num→Num`, `Text+Text→Text`); mixed kinds are errors.

### 5.5 Operator typing

* Arithmetic `+ - * / %`: both operands `Int` or both `Num`
  (`+` also `Text + Text` → concatenation).
* Comparison `< <= > >=`: both `Int` or both `Num` or both `Text`, result `Bool`.
* `== !=`: operands compatible in either direction, result `Bool`.
* `and or not`: operands must be `Bool`, result `Bool`.
* Unary `-`: `Int` or `Num`.
* Indexing `e[i]`: `e` is `List[T]` (`i` is `Int`, result `T`),
  `Map[K,V]` (`i` accepts `K`, result `V`), or `Text` (`i` is `Int`, result
  `Text`).
* Member `e.f`: `e` is a record (field type), a module (member type), or
  `Error` (`.message`, `.kind` — both `Text`).

### 5.6 Truthiness

Conditions of `if`/`while` must be exactly `Bool`. There is no truthiness
coercion.

### 5.7 Scope

* Module top level: globals of that module.
* Function body and every nested block: locals, block-scoped. An inner
  binding shadows an outer one. Sibling blocks do not see each other.
* Closures capture enclosing locals **by reference** (boxed cells): mutations
  inside the closure are visible outside for as long as the closure lives.
* Names resolve innermost-out, then to prelude builtins (§7.1), otherwise the
  compile fails.

---

## 6. Statements

```
block := { stmt }

stmt := let_decl | fix_decl | set_stmt
      | if_stmt | while_stmt | for_stmt
      | return_stmt | break_stmt | continue_stmt
      | raise_stmt | attempt_stmt
      | func_decl | expr_stmt

expr_stmt  := expr "."                      # value discarded (REPL prints it)

if_stmt    := "if" expr "then" block { "else" "if" expr "then" block } [ "else" block ] "end"
while_stmt := "while" expr "do" block "end"
for_stmt   := "for" IDENT "in" expr "do" block "end"
            | "for" IDENT "from" expr "to" expr [ "by" expr ] "do" block "end"

return_stmt := "return" [ expr ] "."
break_stmt  := "break" "."
continue_stmt := "continue" "."
raise_stmt  := "raise" expr "."
attempt_stmt := "attempt" block "rescue" [ IDENT "as" type ] block "end"
```

**`else if` chains.** An `else` directly followed by `if` — including
across line breaks — is parsed as an else-if *chain* link, not as a
nested statement: the whole `if`/`else if`/`else` sequence shares the
single trailing `end` (as in the §1.1 example). Consequently an else
block cannot *begin* with a nested `if`; write the chain form instead.

### 6.1 `for ... in`

Iterates:

* `List[T]` — each element (type `T`),
* `Map[K,V]` — each key (type `K`), values via `m[k]`,
* `Text` — each character as a 1-character `Text`.

### 6.2 `for ... from ... to ... [by ...]`

A counted loop over `Int` bounds. `to` is **inclusive** when the step
reaches it; the loop runs while the counter has not passed the end, so:

* `by 1` (default): `i` takes `start, start+1, …, end`.
* `by -1`: counts downward; `end` may be smaller than `start`.
* `by 0` is a runtime error.

### 6.3 Control flow

`break` leaves the innermost loop; `continue` starts its next iteration.
Both may cross `attempt` boundaries (the VM discards the handlers correctly).
`return` leaves the function immediately; `return` inside `rescue` is legal.

### 6.4 Errors

`raise e.` aborts the current computation with error value `e` (a `Text` is
wrapped into an `Error` with that message). A raised error unwinds the call
stack to the nearest enclosing `attempt` of the running function:

```pooria
attempt
  risky().
rescue problem as Error
  print(problem.message).
end
```

If no handler exists the program stops with exit code 1 and prints a stack
trace. Every runtime fault (division by zero, index out of range, wrong
operand types, field not found, call-stack overflow) is raised as an `Error`
value, so user code can catch its own faults:

```pooria
attempt
  let x be 1 / 0.
rescue e as Error
  print(e.message).    # "division by zero"
end
```

Errors that occur inside `rescue` blocks propagate outward. If a `rescue`
block finishes normally, the error is considered handled.

---

## 7. Expressions

### 7.1 Prelude

Every module implicitly has these bindings (no `use` needed):

```
print(v as Any) as Void      # write v to stdout, formatted, + newline
input(prompt as Text) as Text # write prompt, read a line from stdin
len(v as Any) as Int          # Text chars, List items, Map entries
type_of(v as Any) as Text     # name of the runtime type
to_text(v as Any) as Text     # canonical formatting
to_int(v as Text) as Int      # parse; raises on bad input
to_num(v as Text) as Num      # parse; raises on bad input
assert(cond as Bool, msg as Text) as Void
                              # no-op when cond; otherwise raises
                              # "assertion failed: <msg>" (kind "assertion")
```

Formatting of container values (`print`, `to_text`, diagnostics) is
**depth-limited to 64**: a value nested more deeply — for example a
list that contains itself — prints as `[...]` / `{...}` at the limit
instead of recursing forever. Ordinary programs (nesting far below 64)
are unaffected.

### 7.2 Operator precedence (lowest to highest)

| Level | Operators | Associativity |
|---|---|---|
| 1 | `or` | left |
| 2 | `and` | left |
| 3 | `not` (prefix) | unary |
| 4 | `== != < <= > >=` | left (chains allowed) |
| 5 | `+ -` | left |
| 6 | `* / %` | left |
| 7 | `-` (prefix) | unary |
| 8 | `f(...)` `e[i]` `e.f` | postfix, left |

```pooria
not a and b          # == (not a) and b
x + y * 2 < limit    # x + (y*2) < limit
```

### 7.3 Primary expressions

```
INT | FLOAT | STRING | true | false | nil
| IDENT
| "(" expr ")"
| "[" [ expr { "," expr } ] "]"              # list literal
| "{" [ key ":" expr { "," key ":" expr } ] "}"  # map literal; key := expr
| IDENT "{" [ IDENT ":" expr { "," ... } ] "}"   # record literal
| "function" "(" [ params ] ")" [ "as" type ] block "end"   # anonymous fn
```

### 7.4 Short circuit

`a and b` evaluates `b` only when `a` is `true`; `a or b` only when `a` is
`false`. Both are `Bool`-typed.

---

## 8. Modules

```
use_stmt := "use" ( IDENT | STRING ) "."
```

* `use Math.` imports the standard-library module `Math`.
* `use "helpers".` imports the sibling file `helpers.pooria` (a path relative
  to the importing file, `.pooria` optional).
* `use name.` also resolves to a package installed by `por install`
  (lock-pinned; see `docs/package-manager.md`).

Rules:

1. Imports are resolved at compile time; cyclic imports are an error.
2. A module's top level runs exactly once, before the importing program's
   top level continues (dependency order).
3. All top-level `let`/`fix`/`function`/`type`/`native` declarations of a
   module are exported and reachable as `Name.member`.
4. The importing module must `use` a name before referring to it; otherwise
   the name is unresolved.
5. Code inside an installed package may only import files within that
   package's directory: a quoted relative import that resolves outside
   `.pooria/packages/<name>/<version>/` is a compile error. Project code
   keeps free relative traversal.

```pooria
use Math.
print(Math.sqrt(2.0)).
```

---

## 9. Execution model

1. The compiler reads sources → lexes → parses to an AST → resolves symbols
   and types → lowers to POORIA's linear IR → emits bytecode (`.pbc`).
2. The bytecode file is verified (magic, CRC, bounds, jump targets, stack
   depth agreement) before execution.
3. The VM initializes module global tables, runs module top levels in
   dependency order, then runs `main`.
4. The VM is a stack machine: one operand stack, call frames holding local
   slots, closures with captured cells, per-frame handler stacks.
5. Memory is managed by a mark-and-sweep garbage collector rooted at the VM
   stack, frames, globals and module table.

Memory behavior: values are immutable scalars (`Int`, `Num`, `Bool`, `Nil`)
or references (`Text`, `List`, `Map`, records, functions, cells, modules,
errors). There is no manual memory management; cycles are collected.

Implementation limits (0.1): to keep the recursive-descent front end and the
recursive analyzers off the C stack limit, a program is rejected with a
diagnostic — not a crash — when it exceeds any of: 12000 levels of
expression nesting while parsing, 16000 levels of expression nesting during
type analysis (e.g. very long `a+b+c+...` chains), or 10000 levels of block
nesting (`if`/`while`/function bodies). Generated code stays far below all
three; see `docs/ENGINEERING_AUDIT.md` for the measurements behind them.

Diagnostics: the parser reports up to 10 syntax errors per file — after a
failed statement it resynchronizes at that statement's terminating `.`
so later statements are reported too — then stops; semantic analysis,
which walks the recovered-or-failed parse, reports every error it finds.

---

## 10. Reserved for future versions (NOT in 0.1)

The following are deliberately out of scope for 0.1 and must not be claimed
as working: `finally` blocks, nullable types (`T?`), generics beyond the
built-in `List`/`Map`, operator overloading, methods on records, `import`
renaming, the debugger, a linter and a standalone language server
(`por lsp`). See `ROADMAP.md`. (`por fmt` and `por test` ship and are
tested as of the Phase-4 tooling work.)

---

## 11. Grammar summary (EBNF)

```
program      := { item }
item         := use_stmt | type_decl | func_decl | stmt
use_stmt     := "use" ( IDENT | STRING ) "."
type_decl    := "type" IDENT "{" [ field { "," field } ] "}"
field        := IDENT "as" type
native_decl  := "native" IDENT "(" [ params ] ")" [ "as" type ] "."
func_decl    := "function" IDENT "(" [ params ] ")" [ "as" type ] block "end"
params       := param { "," param }
param        := IDENT "as" type
type         := ( "Int" | "Num" | "Bool" | "Text" | "Void" | "Nil"
                | "Any" | "Func" | "Error" | IDENT )
                [ "[" type { "," type } "]" ]

block        := { stmt }
stmt         := let_decl | fix_decl | set_stmt | if_stmt | while_stmt
              | for_stmt | return_stmt | break_stmt | continue_stmt
              | raise_stmt | attempt_stmt | func_decl | expr_stmt
let_decl     := "let" IDENT [ "as" type ] "be" expr "."
fix_decl     := "fix" IDENT [ "as" type ] "be" expr "."
set_stmt     := "set" lvalue "to" expr "."
lvalue       := IDENT | postfix
if_stmt      := "if" expr "then" block { "else" "if" expr "then" block } [ "else" block ] "end"
while_stmt   := "while" expr "do" block "end"
for_stmt     := "for" IDENT "in" expr "do" block "end"
             |  "for" IDENT "from" expr "to" expr [ "by" expr ] "do" block "end"
return_stmt  := "return" [ expr ] "."
break_stmt   := "break" "."
continue_stmt:= "continue" "."
raise_stmt   := "raise" expr "."
attempt_stmt := "attempt" block "rescue" [ IDENT "as" type ] block "end"
expr_stmt    := expr "."

expr         := or_expr
or_expr      := and_expr { "or" and_expr }
and_expr     := not_expr { "and" not_expr }
not_expr     := "not" not_expr | cmp_expr
cmp_expr     := add_expr { ( "==" | "!=" | "<" | "<=" | ">" | ">=" ) add_expr }
add_expr     := mul_expr { ( "+" | "-" ) mul_expr }
mul_expr     := unary  { ( "*" | "/" | "%" ) unary }
unary        := "-" unary | postfix
postfix      := primary { "(" [ args ] ")" | "[" expr "]" | "." IDENT }
args         := expr { "," expr }
primary      := INT | FLOAT | STRING | "true" | "false" | "nil" | IDENT
              | "(" expr ")"
              | "[" [ expr { "," expr } ] "]"
              | "{" [ expr ":" expr { "," expr ":" expr } ] "}"
              | IDENT "{" [ IDENT ":" expr { "," expr ":" expr } ] "}"
              | "function" "(" [ params ] ")" [ "as" type ] block "end"
```


---

## 12. Standard library

The standard library is embedded from `lib/*.pooria` at build time and loaded
on demand: `use Math.` brings the module into scope, and its members are
reached **qualified** — `Math.sqrt(2.0)` (cross-module calls are always
qualified; a bare name resolves only within the same module or the
prelude). Natives raise catchable `Error` values (`fault` for bad
arguments and bounds, `io` for filesystem failures) — see §6.4.

### 12.1 Math

`sqrt sin cos tan exp log pow atan2` (`log` is the **natural** logarithm),
`abs` (`Num`; `iabs` for `Int`), `min max clamp` (`Num`), `sign` (`Int`:
-1/0/1), `floor ceil round trunc` (`Num` → `Int`), `min_num max_num
abs_num` (native spellings of the `Num` operations).

### 12.2 Strings

`length slice find contains replace split upper lower trim starts_with
ends_with join repeat reverse capitalize count`.

Edge semantics (all covered by tests):

- Indices and lengths are in **code points**, not bytes.
- `slice(t, from, to)` clamps: `from < 0` → 0, `to > len` → len,
  `to < from` → empty string.
- `find` returns a code-point index, `-1` when absent; empty needle → 0.
- `replace` with an empty pattern returns the text unchanged.
- `split(t, "")` splits into single code points; other splits keep empty
  fields.
- `count(t, sub)` counts **non-overlapping** occurrences and returns 0 for
  an empty `sub` (it never hangs on it).
- `repeat` guards: negative count, count > 10⁷, or result > 10⁸ bytes
  raise `fault`.

### 12.3 Collections

`push pop insert remove_at index_of contains keys values has remove
reverse concat sort sum map_list filter reduce any all` over `List`/`Map`,
plus the comparison natives `cmp` and `eq` (total ordering across types).

- `sort` is a stable-for-scalars in-place insertion sort: it mutates and
  returns the same list; `cmp` orders mixed element types deterministically.
- `insert`/`remove_at` raise `fault` on out-of-range indices.
- `map_list filter reduce any all` take a typed anonymous function
  (`function(x as Int) as Int … end`).
- `sum` is `List[Int]` → `Int`; empty list → 0.

### 12.4 IO

`line()` reads a line from stdin; `die(msg)` prints `error: msg` and
exits with status 1.

### 12.5 Files

`read write append exists remove mkdir is_file is_dir list read_lines`.
All paths are `Text`. `read`/`write`/`append`/`remove` raise `io` errors
on failure (catchable with `attempt`/`rescue`); `exists` returns `false`
rather than raising. `read_lines` splits on `\n`.

### 12.6 Time

`now()` wall-clock milliseconds (`Int`), `clock()` **monotonic** seconds
(`Num`), `elapsed(start)` seconds since a `clock()` reading, `sleep(ms)`
(rejects negative values), `date()` a `Map` of local time: `year, month
(1-12), day, hour, minute, second, weekday (0 = Sunday)`.
