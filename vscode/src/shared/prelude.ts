/**
 * Prelude signatures and documentation, taken verbatim from spec/POORIA.md
 * §7.1 (every module implicitly has these eight bindings).
 */

export interface PreludeEntry {
  name: string;
  signature: string;
  doc: string;
}

export const PRELUDE_ENTRIES: PreludeEntry[] = [
  { name: 'print', signature: 'print(v as Any) as Void',
    doc: 'Write v to stdout, formatted, with a trailing newline.' },
  { name: 'input', signature: 'input(prompt as Text) as Text',
    doc: 'Write prompt to stdout, read one line from stdin.' },
  { name: 'len', signature: 'len(v as Any) as Int',
    doc: 'Length: characters of a Text, items of a List, entries of a Map.' },
  { name: 'type_of', signature: 'type_of(v as Any) as Text',
    doc: 'Name of the runtime type of v.' },
  { name: 'to_text', signature: 'to_text(v as Any) as Text',
    doc: 'Canonical text formatting of v.' },
  { name: 'to_int', signature: 'to_int(v as Text) as Int',
    doc: 'Parse Text as Int; raises an Error on bad input.' },
  { name: 'to_num', signature: 'to_num(v as Text) as Num',
    doc: 'Parse Text as Num; raises an Error on bad input.' },
  { name: 'assert', signature: 'assert(cond as Bool, msg as Text) as Void',
    doc: 'No-op when cond is true; otherwise raises an "assertion" error.' },
];

export function preludeEntry(name: string): PreludeEntry | undefined {
  return PRELUDE_ENTRIES.find((p) => p.name === name);
}

/** Built-in type reference (spec §5.1). */
export const BUILTIN_TYPE_DOCS: Record<string, string> = {
  Int: '64-bit signed integer.',
  Num: 'IEEE-754 binary64 float.',
  Bool: '`true` / `false`.',
  Text: 'Immutable UTF-8 string.',
  Void: 'Type of functions that return nothing.',
  Nil: 'Type of `nil`.',
  Any: 'Accepts any value (top type).',
  Func: 'Any function value.',
  Error: 'Runtime error object with `message` and `kind` fields.',
};
