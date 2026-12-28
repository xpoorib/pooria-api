import * as assert from 'assert';
import * as fs from 'fs';
import * as path from 'path';
import * as os from 'os';
import { runProcess } from '../shared/compiler';

const repoRoot = path.join(__dirname, '..', '..', '..');
const porPath = path.join(repoRoot, 'por');
const snippetsPath = path.join(__dirname, '..', '..', 'snippets', 'pooria.json');

/**
 * Substitute snippet placeholders into compilable source.
 * Name-position defaults stay (they declare the name); value-position
 * defaults are mapped to literals that type-check.
 */
const VALUE_MAP: Record<string, string> = {
  value: '1',
  condition: 'true',
  other: 'false',
  'POORIA program': 'POORIA program',
  message: 'boom',
};

function substitute(body: string[]): string {
  let text = body.join('\n');
  text = text.replace(/\$\{(\d+)(?::([^}]*))?\}/g, (_m, idx: string, def?: string) => {
    if (def === undefined) return 'x';
    return VALUE_MAP[def] ?? def;
  });
  text = text.replace(/\$(\d+)/g, 'x');
  return text;
}

describe('snippets', () => {
  let snippets: Record<string, { prefix: string; body: string[]; description: string }>;

  before(() => {
    snippets = JSON.parse(fs.readFileSync(snippetsPath, 'utf8'));
  });

  it('covers the required language constructs', () => {
    const prefixes = Object.values(snippets).map((s) => s.prefix);
    for (const want of ['let', 'fix', 'fun', 'type', 'if', 'ife', 'while',
                        'forr', 'fori', 'usem', 'usef', 'list', 'map', 'try']) {
      assert.ok(prefixes.includes(want), `missing snippet prefix ${want}`);
    }
  });

  it('every snippet compiles with the real `por check`', async function () {
    this.timeout(60000);
    assert.ok(fs.existsSync(porPath), 'compiler built (run make)');
    const failures: string[] = [];
    for (const [name, snip] of Object.entries(snippets)) {
      const src = substitute(snip.body);
      const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'snippet-'));
      const tmp = path.join(dir, 'snippet.pooria');
      fs.writeFileSync(tmp, src, 'utf8');
      // `use "x".` snippets need the sibling module to exist
      if (/use\s+"[\w/]+"/.test(src)) {
        fs.writeFileSync(path.join(dir, 'helpers.pooria'),
          'function helper_thing() as Void\n  print("help").\nend\n', 'utf8');
      }
      const r = await runProcess(porPath, ['check', tmp], { timeoutMs: 10000 });
      fs.rmSync(dir, { recursive: true, force: true });
      if (r.code !== 0) {
        failures.push(`[${name}] ${snip.prefix}\n${src}\n---\n${r.stderr}`);
      }
    }
    assert.deepStrictEqual(failures, [], `snippets failing compile:\n${failures.join('\n')}`);
  });
});
