import * as assert from 'assert';
import { formatPoria } from '../shared/formatter';
import { tokenize } from '../shared/lexer';

const OPTS = { indentSize: 2 };

function tokensOf(src: string): string[] {
  return tokenize(src).filter((t) => t.kind !== 'eof')
    .map((t) => `${t.kind}:${t.text}`);
}

describe('formatter', () => {
  it('is idempotent', () => {
    const src = [
      'use Math.',
      'function f(n as Int) as Int',
      'if n < 0 then',
      'return 0 - n.',
      'end',
      'return n.',
      'end',
      '',
      '',
      'print(to_text(f(-2))).',
    ].join('\n');
    const once = formatPoria(src, OPTS);
    const twice = formatPoria(once, OPTS);
    assert.strictEqual(once, twice, 'format(format(x)) === format(x)');
  });

  it('preserves the token stream (semantics cannot change)', () => {
    const samples = [
      'let x be 1 + 2 * 3.',
      'print("keep   spaces  inside").',
      'type P { a as Int, b as Text }',
      'if a then print("y"). else print("n"). end',
      'for i from 1 to 10 do print(to_text(i)). end',
      'attempt\n  raise "e".\nrescue e as Error\n  print(e.message).\nend',
      '# comment stays\nlet z be nil.',
      'let s be "multi\n  line\n    content".\nlet t be 1.',
    ];
    for (const src of samples) {
      const out = formatPoria(src, OPTS);
      assert.deepStrictEqual(tokensOf(out), tokensOf(src),
        `tokens changed for:\n${src}\n---\n${out}`);
    }
  });

  it('indents nested blocks', () => {
    const src = [
      'function f() as Void',
      'if true then',
      'while false do',
      'print("x").',
      'end',
      'end',
      'end',
    ].join('\n');
    const out = formatPoria(src, OPTS);
    const lines = out.split('\n');
    assert.strictEqual(lines[0], 'function f() as Void');
    assert.strictEqual(lines[1], '  if true then');
    assert.strictEqual(lines[2], '    while false do');
    assert.strictEqual(lines[3], '      print("x").');
    assert.strictEqual(lines[4], '    end');
    assert.strictEqual(lines[5], '  end');
    assert.strictEqual(lines[6], 'end');
  });

  it('aligns else / else-if / end at the if level', () => {
    const src = [
      'if a then',
      'print(1).',
      'else if b then',
      'print(2).',
      'else',
      'print(3).',
      'end',
    ].join('\n');
    const out = formatPoria(src, OPTS);
    const lines = out.split('\n');
    assert.strictEqual(lines[1], '  print(1).');
    assert.strictEqual(lines[2], 'else if b then');
    assert.strictEqual(lines[3], '  print(2).');
    assert.strictEqual(lines[4], 'else');
    assert.strictEqual(lines[5], '  print(3).');
    assert.strictEqual(lines[6], 'end');
  });

  it('keeps one-liners on one line', () => {
    const src = 'if x then print("y"). end\nprint("after").\n';
    const out = formatPoria(src, OPTS);
    assert.strictEqual(out.split('\n')[0], 'if x then print("y"). end');
    assert.strictEqual(out.split('\n')[1], 'print("after").');
  });

  it('never touches multi-line string contents', () => {
    const src = 'let s be "a\n      b\n        c".\nlet t be 1.\n';
    const out = formatPoria(src, { indentSize: 4 });
    assert.ok(out.includes('"a\n      b\n        c"'), 'string bytes preserved');
    const out2 = formatPoria(src, OPTS);
    assert.ok(out2.includes('"a\n      b\n        c"'));
  });

  it('trims trailing whitespace and collapses blank runs', () => {
    const src = 'let a be 1.   \n\n\n\nlet b be 2.  \n';
    const out = formatPoria(src, OPTS);
    assert.strictEqual(out, 'let a be 1.\n\nlet b be 2.\n');
  });

  it('indents multi-line call arguments by paren depth', () => {
    const src = 'foo(1,\n2).\n';
    const out = formatPoria(src, OPTS);
    assert.strictEqual(out, 'foo(1,\n  2).\n');
  });

  it('respects the configured indent size', () => {
    const src = 'if a then\nprint(1).\nend\n';
    const out = formatPoria(src, { indentSize: 4 });
    assert.strictEqual(out.split('\n')[1], '    print(1).');
  });
});
