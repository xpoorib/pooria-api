# Self-hosting readiness assessment

**Status: NOT STARTED.** This is an evidence-based assessment of what a
POORIA-in-POORIA compiler would need today, measured against the current
compiler (`por` 0.1.0). It is not a plan to claim self-hosting; nothing
here changes the position in `ROADMAP.md` Stage 1 ("self-hosting is never
claimed until it is demonstrated").

## What the language already has (verified by running code)

| Capability a compiler front end needs | Status in POORIA 0.1.0 | Evidence |
|---|---|---|
| Rich text processing | ✅ | `Strings` (slice/find/replace/split/join/repeat/reverse/capitalize/count; code-point indexed) |
| Dynamic collections | ✅ | `List[T]`, `Map[K,V]`, `Collections` (sort/map_list/filter/reduce/any/all/cmp/eq) |
| Records & tagged data | ⚠️ partial | closed `type` records and Maps; no tagged-union/enum syntax — an AST would be encoded as Maps or records with a `kind` field |
| Error handling | ✅ | `attempt … rescue e as Error … end`, `raise`; errors carry `kind` + `message` |
| Closures & higher-order functions | ✅ | anonymous functions, `Collections.map_list/filter/reduce` |
| Environment & argv | ✅ | `System.env/env_or/has_env/set_env/unset_env/env_all`, `System.args()`, `System.program_name()` |
| Process & filesystem | ✅ | `System.exec/exec_opts/spawn/wait/shell`, `Files.read/write/append/exists/remove/mkdir/is_file/is_dir/list/read_lines`, `ext/fs_ext.c` (`fs_stat`, `fs_size`, `fs_copy`, `fs_move`, `path_*`, temp dirs) |
| Binary-safe file I/O | ✅ (round-trip verified) | writing `Crypto.bytes_raw(8)` via `Files.write_file` and reading it back yields 8 identical bytes; `len()` counts code points, raw bytes pass through unchanged |
| Deterministic output & formatting | ✅ | `print`, `to_text`, canonical container formatting (depth-limited at 64) |
| Bytecode access / serialization | ⚠️ no POORIA-level API | `.pooria` → bytecode is only exposed as the `por build` CLI / C API; there is no stdlib function to emit or inspect `.pbc` records from POORIA code |
| Bit-level integer ops | ⚠️ missing | no `&`, `|`, `^`, `<<`, `>>` on `Int`; a lexer/parser/bytecode writer can be written with `/`/`%` and lookups, but checksum/CRC/bit-packing code would be awkward and slow |
| Compile-time speed for a bootstrap | ⚠️ unknown | benchmark baseline (2026-12-15, same host, median of 7): compile a 2000-function file **82 ms**; `fib.pooria` 27 ms; `map.pooria` 140 ms; `gc.pooria` 314 ms; `loop.pooria` 607 ms (`bench/run.sh`) — a POORIA compiler running on this VM would be orders of magnitude slower than the C11 one for the same work |
| Language stability freeze | ❌ not frozen | spec still evolving (v0.1); a self-hosted compiler must target a frozen spec |

## Honest blockers (ordered)

1. **No enum/tagged-union type.** An AST/IR is naturally a sum type. It
   can be encoded as `Map`/records with a `kind` key (that is how the
   ecosystem code already models structured data), but it costs
   verbosity and runtime checks. Not a blocker, a friction.
2. **No bitwise operators / integer bit access.** Needed for CRC-32
   (`src/common.c por_crc32`) and compact bytecode packing. Workable via
   `Int` arithmetic, but a real gap for a bytecode writer.
3. **No stdlib bytecode/reader API.** The POORIA compiler would have to
   shell out to `por build` or re-implement the `.pbc` format from the
   spec (`docs/package-format.md` §bytecode, `src/bc.c`). The format is
   documented, so this is doable but duplicates C code.
4. **Performance.** The VM is a tree-free stack machine with a hash-map
   `Map` and GC; no benchmark shows it compiling large inputs quickly.
   Stage 2 explicitly asks for performance work first.
5. **Spec freeze.** Stages 3–5 require a fixed language (v0.2).

## Staged path (unchanged from ROADMAP.md; restated with concrete exits)

- **Stage 2 (readiness):** add bitwise ops, enums or a documented
  tag-encoding convention, and a POORIA-visible bytecode reader/writer
  module; publish VM performance numbers for compile-shaped workloads.
- **Stage 3 (front end):** `bootstrap/lexer.pooria` + `bootstrap/parser.pooria`
  producing token/AST dumps byte-identical to the C front end on the
  whole corpus (`tests/` + `examples/` + `lib/`).
- **Stage 4 (middle/back end):** sema/IR/codegen/`.pbc` writer in POORIA;
  every test program must produce `.pbc` that passes the same verifier
  and runs with identical output under the Stage 1 VM.
- **Stage 5 (bootstrap):** the POORIA compiler compiles its own source
  under the Stage 1 VM; compiling twice yields identical bytecode and the
  full `make test` passes with the self-compiled artifact. Only then is
  "self-hosting" claimed.

## What is explicitly **not** claimed

- No part of this repository is self-hosted today.
- The ecosystem modules (`lib/App.pooria`, `Web.pooria`, …) are POORIA code,
  not a compiler; they do not move any stage forward by themselves.
- The benchmark numbers above are single-host, single-run medians from
  `bench/run.sh` and are not cross-language or cross-machine claims.
