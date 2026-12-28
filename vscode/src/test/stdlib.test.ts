import * as assert from 'assert';
import * as fs from 'fs';
import * as path from 'path';
import { STDLIB, stdlibModule, findStdlibMembers } from '../shared/workspaceIndex';
import { PRELUDE_ENTRIES } from '../shared/prelude';

const repoRoot = path.join(__dirname, '..', '..', '..');

describe('stdlib catalog', () => {
  it('covers every module in lib/*.pooria', () => {
    const libDir = path.join(repoRoot, 'lib');
    const files = fs.readdirSync(libDir).filter((f) => f.endsWith('.pooria')).sort();
    const names = STDLIB.map((m) => m.name).sort();
    assert.deepStrictEqual(names, files.map((f) => f.replace(/\.pooria$/, '')).sort());
  });

  it('catalog symbols actually exist in the library sources', () => {
    const libDir = path.join(repoRoot, 'lib');
    for (const m of STDLIB) {
      const text = fs.readFileSync(path.join(libDir, `${m.name}.pooria`), 'utf8');
      for (const s of m.symbols) {
        const re = new RegExp(
          `\\b(function|native|fix|let|type)\\s+${s.name}\\b`);
        assert.match(text, re, `${m.name}: ${s.name} present in source`);
      }
    }
  });

  it('finds well-known members', () => {
    const sqrt = findStdlibMembers('sqrt');
    assert.ok(sqrt.some((x) => x.module === 'Math'));
    const push = findStdlibMembers('list_push');
    assert.ok(push.some((x) => x.module === 'Collections'));
    const m = stdlibModule('Strings')!;
    assert.ok(m.symbols.some((s) => s.name === 'slice'));
    assert.ok(stdlibModule('nope') === undefined);
  });

  it('carries the module header comment as module documentation', () => {
    const math = stdlibModule('Math')!;
    assert.ok(math.doc, 'Math module doc captured');
    assert.match(math.doc!, /Math module/);
    const io = stdlibModule('IO')!;
    assert.ok(io.doc !== undefined || io.symbols.length > 0);
  });

  it('prelude matches the spec (8 names, incl. assert)', () => {
    assert.strictEqual(PRELUDE_ENTRIES.length, 8);
    assert.ok(PRELUDE_ENTRIES.some((p) => p.name === 'assert'));
  });

  it('bundled library files ship with the extension', () => {
    for (const m of STDLIB) {
      assert.ok(m.bundled, `${m.name} has bundled path`);
      const p = path.join(__dirname, '..', '..', '..', 'vscode', m.bundled!);
      assert.ok(fs.existsSync(p), `bundled copy exists: ${m.bundled}`);
    }
  });
});
