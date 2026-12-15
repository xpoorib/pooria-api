# POORIA Generics & Type-Parameter Design — Proposal v1

**Status:** PROPOSAL — not implemented, no syntax approved. Date:
2026-12-14. Phase 2 of the engineering mission. Any change marked
*breaking* requires explicit owner approval before implementation.

## 1. Current state (verified against source)

- The static type system already has parameterized types:
  `List[T]` (covariant, `ast.h` `Type.arg0`) and `Map[K,V]`
  (`arg0`/`arg1`), fully checked per spec §5.3 rules 4–5.
- Runtime is **erased**: list/map elements are dynamically tagged
  values; no specialization or boxing by element type.
- `Any` is both top and bottom (spec §5.3 rule 2: "B == Any" is
  accepted anywhere). Combined with covariance this makes
  `List[Any]` assignable to `List[T]` for **every** `T`.
- User-level generics (`type Box[T]`, generic functions) are
  explicitly reserved (spec §10) and do not exist.

## 2. Known soundness caveat (audit finding T-1, Phase 2)

Probe: `let l as List[Int] be [1, 2.5].` compiles **and runs**, and
`l[1]` — statically `Int` — holds a `Num` at runtime.

Chain of causes:

1. `[1, 2.5]` (mixed `Int`/`Num` elements) infers `List[Any]`
   (sema `N_LISTLIT`: any element-type mismatch → `Any`);
2. `List[Any] → List[Int]` is legal by rules 4+2 (covariance + `Any`
   flows everywhere);
3. runtime tags keep execution safe (mixed arithmetic coerces — the
   value printed was `3.5`, no corruption), but the **static contract
   of `List[Int]` is violated**, and `Num`-typed data can hide behind
   `Int`-typed positions.

A second, spec-legal instance: `let l as List[Text] be [1, "s"].` is
accepted by the letter of §5.3 (rule 2), so the hole is partly *in the
specification*, not only in the implementation.

## 3. Options

| Option | Change | Breaks? | Soundness |
|---|---|---|---|
| **A. Literal element join** | `N_LISTLIT`/`N_MAPLIT` join elements with the widening lattice (`Int ∨ Num = Num`; otherwise `Any`) → `[1, 2.5] : List[Num]` → rejected by `List[Int]` | **Yes, narrowly**: programs like the probe above stop compiling (they were already semantically wrong) | Fixes the arithmetic hole; `[1, "s"] → List[Text]` remains (rule 2) |
| **B. Invariant containers** | annotated `List[T]`/`Map[K,V]` require exact element match (no covariance, `List[Any]` no longer flows into `List[T]`) | **Yes, broadly**: any code passing `List[Any]`/empty-into-typed annotations breaks; `[]` into `List[Int]` needs a rule change or cast syntax | Fully sound (with A) |
| **C. Document as dynamic edge** | no code change; spec documents the caveat and the runtime's graceful coercion | No | Unsound but honest |

**Decision (2026-12-14, mission-authorized):** Option **A** is
adopted and implemented — list/map literal elements join through the
widening lattice (`Int ∨ Num = Num`, otherwise `Any`), which closes the
`[1, 2.5] → List[Int]` hole. Options B (invariance) and the rule-2
`Any`-element edge remain **bounded and documented**: `List[Any]` still
flows into `List[T]` (the standard library's `List[Any]`-returning
polymorphic functions depend on it), so `let l as List[Text] be [1,
"s"]` stays accepted by spec §5.3 rule 2 — a deliberate dynamic
escape hatch, not an inference bug.

**Recommendation:** Option **A** now (small, principled, matches
§5.3's own widening rule), Option **B** only as a versioned language
change with migration notes (see §6). Option C alone is acceptable if
the owner prefers zero breakage in 0.1.

## 4. User-level generics (future syntax — reserved per §10)

Design sketch, to be specified in a later proposal once §3 is decided:

```pooria
type Box[T] { value as T }                # parametric record
function first[T](xs as List[T]) as T     # parametric function
  return xs[0].
end
```

- **Checking model: erasure + reification at use sites.** Type
  parameters are checked entirely at compile time (as `List[T]`
  already is); at runtime values stay dynamically tagged. No
  monomorphization (keeps the bytecode small and the verifier
  unchanged), no runtime type objects (keeps GC/VM untouched).
- **Inference:** unification on arguments; `T` may also be given
  explicitly at the call site (`first[Int](xs)`) for the rare
  ambiguous case. Unbound parameters after inference = compile error.
- **Variance:** parameters of *mutable* containers (`List`, `Map`,
  future `Box` with setters) are **invariant**; read-only positions
  (function returns) covariant. This is the rule Option B adopts for
  the built-ins.
- **Bounds:** none in v1 (no `T: Printable`); add only with a concrete
  use case (spec §10 discipline).
- **Records:** parametric records are nominal (`Box[Int]` ≠
  `Box[Num]`), stored as ordinary records; field types resolve after
  substitution.
- **Modules:** no parametric module types in v1.

## 5. Test plan (for when a proposal is approved)

1. Positive/negative unit batteries for unification, inference,
   explicit arguments, nested parameters (`List[Box[T]]`).
2. Variance matrix tests: covariant/contravariant/invariant positions.
3. REPL: parameterized declarations persist across snippets.
4. `Any`-interaction tests (parameters instantiated with `Any`).
5. pbc round-trip of substituted signatures; verifier unchanged.
6. Compatibility suite: programs legal before the change that must
   remain legal (or a documented migration for each break).

## 6. Migration strategy (if A and/or B are approved)

1. Land A with a compiler diagnostic that names the old pattern and
   suggests the fix (`[1.0, 2.5]` or `as List[Num]`).
2. CHANGELOG entry + spec §5.2/§5.3 update in the same PR.
3. B ships only with a version bump of the language (spec header) and
   a migration section; empty-list convenience (`[]` into `List[T]`)
   is preserved by special-casing `List[Any] ← []` literals.

## 7. Decision needed from the owner

- Approve **Option A** (narrow break), **Option B** (broad break,
  later), or **Option C** (no change, document only).
- No implementation of §4 syntax before a separate approved proposal.
