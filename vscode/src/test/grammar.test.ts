import * as assert from 'assert';
import * as fs from 'fs';
import * as path from 'path';
import { Registry, INITIAL } from 'vscode-textmate';
import { loadWASM, OnigScanner, OnigString } from 'vscode-oniguruma';

const repoRoot = path.join(__dirname, '..', '..', '..');

let registry: Registry;
let grammarLoaded: Promise<any>;

function loadGrammar(): Promise<any> {
  if (!grammarLoaded) {
    grammarLoaded = (async () => {
      const wasmPath = path.join(__dirname, '..', '..', 'node_modules',
        'vscode-oniguruma', 'release', 'onig.wasm');
      const wasmBin = fs.readFileSync(wasmPath).buffer;
      await loadWASM(wasmBin);
      registry = new Registry({
        onigLib: Promise.resolve({
          createOnigScanner: (patterns: string[]) => new OnigScanner(patterns),
          createOnigString: (s: string) => new OnigString(s),
        }),
        loadGrammar: async (scopeName: string) => {
          if (scopeName === 'source.pooriaia') {
            const raw = JSON.parse(fs.readFileSync(
              path.join(repoRoot, 'vscode', 'syntaxes', 'pooria.tmLanguage.json'), 'utf8'));
            return {
              scopeName: 'source.pooriaia',
              patterns: raw.patterns,
              repository: raw.repository,
              name: raw.name,
            };
          }
          return null;
        },
      });
      return registry.loadGrammar('source.pooriaia');
    })();
  }
  return grammarLoaded;
}

/** Tokenize one line; returns [{text, scopes}]. */
async function tokenizeLine(line: string): Promise<{ text: string; scopes: string }[]> {
  const grammar = await loadGrammar();
  const result = grammar.tokenizeLine(line, INITIAL);
  const out: { text: string; scopes: string }[] = [];
  for (const t of result.tokens) {
    out.push({
      text: line.slice(t.startIndex, t.endIndex),
      scopes: t.scopes.join(' '),
    });
  }
  return out;
}

function hasScope(tokens: { text: string; scopes: string }[], text: string, scope: string): boolean {
  return tokens.some((t) => t.text === text && t.scopes.includes(scope));
}

describe('TextMate grammar', () => {
  it('loads source.pooriaia', async () => {
    const g = await loadGrammar();
    assert.ok(g, 'grammar loaded');
    const toks = await tokenizeLine('let x be 1.');
    assert.ok(toks.length > 0, 'tokenizes');
  });

  it('highlights keywords', async () => {
    const toks = await tokenizeLine('while i < 10 do');
    assert.ok(hasScope(toks, 'while', 'keyword.control.pooriaia'), 'while keyword');
    assert.ok(hasScope(toks, 'do', 'keyword.control.pooriaia'), 'do keyword');
    assert.ok(hasScope(toks, 'let'.replace('let', 'i'), 'keyword.control.pooriaia') === false);
  });

  it('highlights declaration keywords and declared names', async () => {
    const toks = await tokenizeLine('function add(a as Int) as Int');
    assert.ok(hasScope(toks, 'function', 'keyword.declaration.pooriaia'));
    assert.ok(hasScope(toks, 'add', 'entity.name.function.pooriaia'));
    assert.ok(hasScope(toks, 'as', 'keyword.declaration.pooriaia'));
    assert.ok(hasScope(toks, 'Int', 'storage.type.pooriaia'));
  });

  it('highlights type declarations', async () => {
    const toks = await tokenizeLine('type Point { x as Int }');
    assert.ok(hasScope(toks, 'type', 'keyword.declaration.pooriaia'));
    assert.ok(hasScope(toks, 'Point', 'entity.name.type.pooriaia'));
    assert.ok(hasScope(toks, 'Int', 'storage.type.pooriaia'));
  });

  it('highlights strings with escapes', async () => {
    const toks = await tokenizeLine('print("a\\nb")');
    const str = toks.find((t) => t.text.includes('a') && t.scopes.includes('string.quoted.double.pooriaia'));
    assert.ok(str, 'string scope present');
    const esc = toks.find((t) => t.text === '\\n' && t.scopes.includes('constant.character.escape.pooriaia'));
    assert.ok(esc, 'escape scope present');
  });

  it('highlights numbers incl. hex and floats', async () => {
    let toks = await tokenizeLine('let x be 0xFF.');
    assert.ok(hasScope(toks, '0xFF', 'constant.numeric.hex.pooriaia'));
    toks = await tokenizeLine('let pi be 3.14.');
    assert.ok(hasScope(toks, '3.14', 'constant.numeric.decimal.pooriaia'));
    toks = await tokenizeLine('set x to 5.');
    assert.ok(hasScope(toks, '5', 'constant.numeric.decimal.pooriaia'));
    assert.ok(hasScope(toks, '.', 'punctuation.terminator.pooriaia'));
  });

  it('highlights comments', async () => {
    const toks = await tokenizeLine('let x be 1. # note');
    const c = toks.find((t) => t.text.startsWith('#'));
    assert.ok(c && c.scopes.includes('comment.line.number-sign.pooriaia'));
  });

  it('highlights prelude calls and plain calls', async () => {
    const toks = await tokenizeLine('print(triple(4)).');
    assert.ok(hasScope(toks, 'print', 'support.function.pooriaia'));
    assert.ok(hasScope(toks, 'triple', 'variable.function.pooriaia'));
  });

  it('highlights booleans and nil', async () => {
    let toks = await tokenizeLine('let ok be true.');
    assert.ok(hasScope(toks, 'true', 'constant.language.boolean.pooriaia'));
    toks = await tokenizeLine('let v be nil.');
    assert.ok(hasScope(toks, 'nil', 'constant.language.nil.pooriaia'));
  });

  it('flags invalid = (no = operator in POORIA)', async () => {
    const toks = await tokenizeLine('x = 1');
    assert.ok(toks.some((t) => t.scopes.includes('invalid.illegal.pooriaia')),
      'invalid scope on =');
  });

  it('member access vs statement terminator', async () => {
    const toks = await tokenizeLine('origin.x.');
    assert.ok(hasScope(toks, '.', 'punctuation.accessor.pooriaia'));
    const last = toks.filter((t) => t.text === '.');
    assert.ok(last.some((t) => t.scopes.includes('punctuation.terminator.pooriaia')));
  });

  it('spans multi-line strings', async () => {
    const grammar = await loadGrammar();
    const l1 = 'let s be "start';
    const r1 = grammar.tokenizeLine(l1, INITIAL);
    const after = r1.ruleStack;
    const l2 = 'end".';
    const r2 = grammar.tokenizeLine(l2, after);
    const t2 = r2.tokens.map((t: any) => ({
      text: l2.slice(t.startIndex, t.endIndex), scopes: t.scopes.join(' '),
    }));
    assert.ok(t2.some((t: any) => t.scopes.includes('string.quoted.double.pooriaia')),
      'continues string on next line');
    assert.ok(t2.some((t: any) => t.text === '.' && t.scopes.includes('punctuation.terminator.pooriaia')),
      'terminator after string closes');
  });
});
