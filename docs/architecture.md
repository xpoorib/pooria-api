# POORIA architecture

One sentence: a classic multi-stage compiler front end feeding a custom
bytecode verifier and a stack VM, all in C11 with no external dependencies
beyond libc/libm.

```
source text
   │  src/source.c          line/column tracking, file + string sources
   ▼
lexer (src/lexer.c)         tokens; dual-`.` rule (statement `.` vs member/float)
   ▼
parser (src/parser.c)       recursive descent → AST (src/ast.h), arena-allocated
   ▼
sema (src/sema.c)           scopes, symbol table, type checker; annotates AST
   │                        nodes with resolution (local/upval/global), slots,
   │                        signatures, record defs; inserts Int→Num widening
   ▼
IR (src/ir.h, src/lower.c)  stack IR with labels, forward/backward jumps,
   │                        try regions; lowered to relative bytecode
   ▼
codegen (src/codegen.c)     AST → IR → bytecode; closures capture cells,
   │                        records/iterators/loops emitted here
   ▼
image (src/bc.h/.c)         consts, protos, record defs, module defs
   │
   ├─► verifier (src/verify.c)   3 phases: linear decode+bounds, jump
   │                             boundaries, stack-depth dataflow
   ├─► format (src/format.c)     .pbc = 16-byte header (magic, version,
   │                             flags, length, CRC32) + bounded payload
   ▼
VM (src/vm.c)               operand stack + call frames; run() dispatches;
   │                        try marks unwind to handlers; overflow guards
   ├─► values (src/value.c) tagged 16-byte Values: Nil Bool Int Num + objects
   ├─► GC (src/gc.c)        mark-sweep; roots = stack, module globals, error
   └─► natives (src/natives.c) ~70 primitives bound by name through the
                               native registry (math, strings, collections,
                               io, files, time)
```

## Module system

- `use Name.` imports a standard-library module (embedded from `lib/*.pooria`
  into `src/stdlib_gen.c` at build time by `tools/embed.py`).
- `use "path".` imports a file relative to the importing file (`.pooria`
  appended when missing). Quoted imports from inside an installed package
  (`.pooria/packages/<name>/<version>/`) may not escape that directory
  (audit F-9); project files keep free relative traversal.
- `use name.` also resolves to an installed package: manifest walk-up from
  the importing file, version pinned by `pooria.lock`, files integrity-
  checked at install time (see `docs/package-manager.md`). No package code
  or scripts ever run on install.
- The driver (`src/compile.c`) compiles dependencies on demand, detects
  cycles via a loading stack, and registers modules in dependency order.
- Module bindings are runtime `ModuleObj` values held in globals; member
  access is checked statically against the imported module's symbol table.

## Frames, cells, closures

- Locals live in the frame's stack slice; captured locals are boxed in
  `Cell` objects (`OP_BOX`) so inner closures share mutation.
- `MAKE_CLOSURE` copies the capture list (local cells from the enclosing
  frame, or inherited upvalues) into the new `Closure`.
- Every object reference held across an allocation must be rooted (stack or
  globals); natives building containers incrementally push/pop roots.

## Error model

Compile errors are diagnostics with file/line/col (`DiagList`); the CLI
prints them and exits 1. Runtime errors are `Error` values (`message`,
`kind`) raised by opcodes or natives, unwound by `attempt ... rescue e as
Error`; uncaught errors print `pooria: uncaught error (kind): message` plus
a stack trace (`at name (line N)`) and exit 1.

## Verification & trust boundary

Nothing executes unverified: freshly compiled images run through
`image_verify`, and `.pbc` loads re-verify after header/CRC checks. The
verifier proves operand bounds (slots, constants, protos, modules,
captures), jump targets land on instruction boundaries, and a dataflow pass
establishes stack depth agreement at merges with no underflow or
fall-off-end, under a 16384-value stack cap.

## REPL

A `CompileSession` lives across snippets. The main module's symbols and
global slots persist (`sema` re-seeds module scope from stored symbols); the
VM keeps a stable `Image *` while its arrays grow, because live objects
reference protos/records/modules **by index**, not pointer.
