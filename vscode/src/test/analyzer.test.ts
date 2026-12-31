import * as assert from 'assert';
import { analyze, visibleSymbols, declIdOf } from '../shared/analyzer';
import { WorkspaceIndex, pathToUri } from '../shared/workspaceIndex';

const URI = 'file:///project/main.pooria';

describe('analyzer', () => {
  it('finds module symbols with signatures and docs', () => {
    const src = [
      '# Add two numbers.',
      'function add(a as Int, b as Int) as Int',
      '  return a + b.',
      'end',
      '',
      'type Point { x as Int, y as Int }',
      'let origin be Point { x: 0, y: 0 }.',
      'native custom_thing(v as Text) as Int.',
      'fix LIMIT as Int be 10.',
    ].join('\n');
    const a = analyze(URI, src);
    const names = a.symbols.map((s) => s.name);
    assert.deepStrictEqual(names.sort(),
      ['LIMIT', 'Point', 'add', 'custom_thing', 'origin'].sort());

    const add = a.symbols.find((s) => s.name === 'add')!;
    assert.strictEqual(add.kind, 'function');
    assert.strictEqual(add.detail, 'function add(a as Int, b as Int) as Int');
    assert.strictEqual(add.doc, 'Add two numbers.');
    assert.strictEqual(add.params!.length, 2);
    assert.strictEqual(add.params![1].type, 'Int');

    const pt = a.symbols.find((s) => s.name === 'Point')!;
    assert.strictEqual(pt.kind, 'record');
    assert.deepStrictEqual(pt.fields!.map((f) => `${f.name}:${f.type}`),
      ['x:Int', 'y:Int']);
  });

  it('tracks imports (module and file forms)', () => {
    const a = analyze(URI, 'use Math.\nuse "helpers".\nuse "sub/dir/tools.pooria".\n');
    assert.deepStrictEqual(a.imports.map((i) => i.name),
      ['Math', 'helpers', 'tools']);
    assert.strictEqual(a.imports[1].path, 'helpers');
    assert.strictEqual(a.imports[2].path, 'sub/dir/tools.pooria');
  });

  it('resolves locals, params and prelude; flags unknown names', () => {
    const src = [
      'function f(n as Int) as Int',
      '  let doubled be n * 2.',
      '  return doubled + missing_thing.',
      'end',
    ].join('\n');
    const a = analyze(URI, src);
    const byName = (n: string) => a.occurrences.filter((o) => o.name === n);
    assert.strictEqual(byName('n')[0].resolved.kind, 'symbol');
    assert.strictEqual(byName('doubled')[0].resolved.kind, 'symbol');
    const miss = byName('missing_thing')[0];
    assert.strictEqual(miss.resolved.kind, 'unresolved');
    assert.strictEqual(byName('print').length, 0);
    // prelude usage:
    const a2 = analyze(URI, 'print("x").\n');
    assert.strictEqual(a2.occurrences[0].resolved.kind, 'prelude');
    // assert is the 8th prelude name (spec §7.1) — must not be "unresolved"
    const a3 = analyze(URI, 'assert(true, "ok").\n');
    assert.strictEqual(a3.occurrences[0].resolved.kind, 'prelude');
  });

  it('scopes block locals and parameters', () => {
    const src = [
      'function g(flag as Bool) as Void',
      '  if flag then',
      '    let inner be 1.',
      '    print(to_text(inner)).',
      '  end',
      '  print(to_text(flag)).',
      'end',
    ].join('\n');
    const a = analyze(URI, src);
    const innerUses = a.occurrences.filter((o) => o.name === 'inner');
    assert.ok(innerUses.length >= 2);
    for (const o of innerUses) assert.strictEqual(o.resolved.kind, 'symbol');
    // `inner` is declared in the then-scope; its decl exists as a symbol
    const scopesWithInner = a.scopes.filter((s) =>
      s.symbols.some((sy) => sy.name === 'inner'));
    assert.strictEqual(scopesWithInner.length, 1);
  });

  it('tracks for-loop variables and rescue bindings', () => {
    const src = [
      'for i from 1 to 3 do',
      '  print(to_text(i)).',
      'end',
      'attempt',
      '  raise "x".',
      'rescue e as Error',
      '  print(e.message).',
      'end',
    ].join('\n');
    const a = analyze(URI, src);
    const iOcc = a.occurrences.filter((o) => o.name === 'i');
    assert.ok(iOcc.length >= 2, 'loop var occurrences');
    for (const o of iOcc) assert.strictEqual(o.resolved.kind, 'symbol');
    const eOcc = a.occurrences.filter((o) => o.name === 'e');
    assert.ok(eOcc.length >= 2, 'rescue binding occurrences');
    assert.strictEqual(eOcc[0].resolved.kind, 'symbol');
  });

  it('records call sites with argument markers', () => {
    const a = analyze(URI, 'add(1, 2, 3).\n');
    assert.strictEqual(a.calls.length, 1);
    const c = a.calls[0];
    assert.strictEqual(c.calleeName, 'add');
    assert.strictEqual(c.argMarkers.length, 3, 'open paren + 2 commas');
  });

  it('handles else-if chains with a single end (scope balance)', () => {
    const src = [
      'let r be 0.',
      'if r == 0 then',
      '  print("a").',
      'else if r == 1 then',
      '  print("b").',
      'else',
      '  print("c").',
      'end',
      'let after be 1.',
    ].join('\n');
    const a = analyze(URI, src);
    // every scope must be closed by the end of the file
    for (const s of a.scopes) assert.ok(s.end >= 0, `scope ${s.id} closed`);
    const after = a.occurrences.find((o) => o.name === 'after');
    assert.ok(after, 'statement after the if-chain still analyzed');
    assert.strictEqual(after!.resolved.kind, 'symbol');
  });

  it('recognizes record literal field labels', () => {
    const src = 'type Point { x as Int }\nlet p be Point { x: 1 }.\n';
    const a = analyze(URI, src);
    const label = a.occurrences.find((o) => o.name === 'x' &&
      o.resolved.kind === 'fieldLabel');
    assert.ok(label, 'field label occurrence');
    if (label && label.resolved.kind === 'fieldLabel') {
      assert.strictEqual(label.resolved.recordName, 'Point');
    }
  });

  it('visibleSymbols returns innermost-first scope chain', () => {
    const src = [
      'let top be 1.',
      'function h() as Void',
      '  let inside be 2.',
      '  let after be 3.',
      'end',
    ].join('\n');
    const a = analyze(URI, src);
    const idx = a.occurrences.find((o) => o.name === 'after')!;
    const vis = visibleSymbols(a, idx.start).map((s) => s.name);
    assert.ok(vis.includes('after'));
    assert.ok(vis.includes('inside'));
    assert.ok(vis.includes('top'));
    assert.ok(vis.indexOf('after') < vis.indexOf('top'), 'inner first');
    assert.ok(vis.includes('h'), 'module-level function is in the module scope');
  });

  it('produces lex diagnostics for invalid tokens', () => {
    const a = analyze(URI, 'let x be 1 = 2.\n');
    assert.ok(a.lexDiagnostics.length >= 1);
    assert.match(a.lexDiagnostics[0].message, /'='/);
  });

  it('declIdOf is stable', () => {
    assert.strictEqual(declIdOf('u', 5), 'u#5');
  });
});

describe('workspace index', () => {
  it('resolves file imports and members across files', () => {
    const idx = new WorkspaceIndex();
    const helpersPath = '/project/helpers.pooria';
    const mainPath = '/project/main.pooria';
    idx.update(pathToUri(helpersPath), helpersPath,
      'function triple(n as Int) as Int\n  return n * 3.\nend\n');
    idx.update(pathToUri(mainPath), mainPath,
      'use "helpers".\nprint(to_text(helpers.triple(4))).\n');

    const main = idx.get(pathToUri(mainPath))!;
    const member = main.analysis.occurrences.find((o) => o.name === 'triple')!;
    const target = idx.resolve(main.analysis, member);
    assert.ok(target, 'member resolves');
    assert.strictEqual(target!.type, 'symbol');
    if (target!.type === 'symbol') {
      assert.strictEqual(target!.sym.name, 'triple');
      assert.strictEqual(target!.uri, pathToUri(helpersPath));
    }
  });

  it('resolves stdlib module members via the catalog', () => {
    const idx = new WorkspaceIndex();
    const mainPath = '/project/m.pooria';
    idx.update(pathToUri(mainPath), mainPath, 'use Math.\nprint(to_text(Math.sqrt(4.0))).\n');
    const m = idx.get(pathToUri(mainPath))!;
    const member = m.analysis.occurrences.find((o) => o.name === 'sqrt')!;
    const target = idx.resolve(m.analysis, member);
    assert.strictEqual(target?.type, 'stdlib');
    if (target?.type === 'stdlib') {
      assert.strictEqual(target.module, 'Math');
      assert.match(target.sym.detail, /sqrt/);
    }
  });
});
