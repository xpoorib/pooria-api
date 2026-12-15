import * as assert from 'assert';
import { tokenize, KEYWORDS, BUILTIN_TYPES, PRELUDE } from '../shared/lexer';

function kinds(src: string): { kind: string; text: string }[] {
  return tokenize(src).filter((t) => t.kind !== 'eof')
    .map((t) => ({ kind: t.kind, text: t.text }));
}

describe('lexer', () => {
  it('tokenizes the 32 keywords from spec §2.4', () => {
    const src = 'use type function native as let fix be set to if then else while do ' +
      'for in from by return break continue raise attempt rescue end and or not true false nil';
    const ks = kinds(src);
    assert.strictEqual(ks.length, 32);
    for (const k of ks) assert.strictEqual(k.kind, 'keyword', k.text);
    assert.strictEqual(KEYWORDS.size, 32);
  });

  it('distinguishes integers, floats and the dual-dot rule', () => {
    assert.deepStrictEqual(kinds('42').map((t) => t.kind), ['int']);
    assert.deepStrictEqual(kinds('1_000').map((t) => t.kind), ['int']);
    assert.deepStrictEqual(kinds('0xFF').map((t) => t.kind), ['int']);
    assert.deepStrictEqual(kinds('0xdead_beef').map((t) => t.kind), ['int']);
    assert.deepStrictEqual(kinds('3.14').map((t) => t.kind), ['float']);
    assert.deepStrictEqual(kinds('1_0.5').map((t) => t.kind), ['float']);
    assert.deepStrictEqual(kinds('2e10').map((t) => t.kind), ['float']);
    assert.deepStrictEqual(kinds('6.02e-23').map((t) => t.kind), ['float']);
    assert.deepStrictEqual(kinds('1.5E+3').map((t) => t.kind), ['float']);
    // `5.` is int + statement terminator; `a.b` is ident . ident
    assert.deepStrictEqual(kinds('5.').map((t) => t.kind), ['int', 'op']);
    assert.deepStrictEqual(kinds('a.b').map((t) => t.kind), ['ident', 'op', 'ident']);
    assert.deepStrictEqual(kinds('set x to 5.').map((t) => t.kind),
      ['keyword', 'ident', 'keyword', 'int', 'op']);
  });

  it('lexes strings, escapes and multi-line strings', () => {
    const s = kinds('"line\\n\\ttab \\"q\\" back\\\\slash"');
    assert.strictEqual(s.length, 1);
    assert.strictEqual(s[0].kind, 'string');
    const multi = tokenize('let s be "a\nb".');
    const str = multi.find((t) => t.kind === 'string');
    assert.ok(str, 'multi-line string token');
    assert.ok(str!.text.includes('\n'));
    const bad = kinds('"unterminated');
    assert.strictEqual(bad[0].kind, 'error');
    const esc = kinds('"bad \\q escape"');
    assert.strictEqual(esc[0].kind, 'error');
  });

  it('lexes comments to end of line', () => {
    const s = kinds('let x be 1. # trailing comment');
    assert.strictEqual(s[s.length - 1].kind, 'comment');
    assert.strictEqual(s[s.length - 1].text, '# trailing comment');
  });

  it('rejects the = operator with a helpful message', () => {
    const t = kinds('x = 1');
    const eq = t.find((x) => x.kind === 'error');
    assert.ok(eq, 'bare = is an error token');
    const full = tokenize('x = 1');
    const err = full.find((x) => x.kind === 'error');
    assert.match(err!.message ?? '', /no '=' operator/);
  });

  it('flags malformed numbers', () => {
    assert.strictEqual(kinds('123abc')[0].kind, 'error');
    assert.strictEqual(kinds('0x')[0].kind, 'error');
  });

  it('knows built-in types and the prelude', () => {
    assert.strictEqual(BUILTIN_TYPES.size, 9);
    assert.deepStrictEqual([...PRELUDE].sort(),
      ['assert', 'input', 'len', 'print', 'to_int', 'to_num', 'to_text', 'type_of']);
  });

  it('reports positions 0-based', () => {
    const toks = tokenize('let\n  x');
    const x = toks.find((t) => t.text === 'x')!;
    assert.strictEqual(x.line, 1);
    assert.strictEqual(x.col, 2);
  });
});
