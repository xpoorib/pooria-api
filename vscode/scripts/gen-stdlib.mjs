/**
 * Generates src/shared/stdlib.json (and bundled lib/*.pooria copies) from the
 * reference standard library in ../../lib using the shared analyzer.
 *
 * Run: node scripts/gen-stdlib.mjs   (after `tsc -p tsconfig.shared.json`)
 */

import { createRequire } from 'module';
import * as fs from 'fs';
import * as path from 'path';
import { fileURLToPath } from 'url';

const require = createRequire(import.meta.url);
const here = path.dirname(fileURLToPath(import.meta.url));
const extRoot = path.join(here, '..');
const repoRoot = path.join(extRoot, '..');
const libDir = path.join(repoRoot, 'lib');

const { analyze } = require(path.join(extRoot, 'out/shared/analyzer.js'));

const files = fs.readdirSync(libDir).filter((f) => f.endsWith('.pooria')).sort();
const modules = [];

for (const f of files) {
  const name = f.replace(/\.pooria$/, '');
  const text = fs.readFileSync(path.join(libDir, f), 'utf8');
  const a = analyze(`stdlib:${name}`, text);
  // module header comment: first run of # lines at the top of the file
  const header = [];
  for (const line of text.split('\n')) {
    const t = line.trim();
    if (t.startsWith('#')) header.push(t.replace(/^#\s?/, ''));
    else if (t === '' && header.length) continue;
    else break;
  }
  const doc = header.length ? header.join('\n') : undefined;
  // `use X.` inside a library file creates a module symbol — not a member
  const symbols = a.symbols.filter((s) => s.kind !== 'module').map((s) => {
    const o = { name: s.name, kind: s.kind, detail: s.detail };
    if (s.doc) o.doc = s.doc;
    if (s.params) o.params = s.params.map((p) => ({ name: p.name, type: p.type }));
    if (s.ret) o.ret = s.ret;
    if (s.fields) o.fields = s.fields.map((fd) => ({ name: fd.name, type: fd.type }));
    return o;
  });
  const mod = { name, bundled: `lib/${f}`, symbols };
  if (doc) mod.doc = doc;
  modules.push(mod);
}

const out = { modules };
const jsonPath = path.join(extRoot, 'src/shared/stdlib.json');
fs.writeFileSync(jsonPath, JSON.stringify(out, null, 2) + '\n');

// bundle the library sources so jump-to-definition works offline
const bundleDir = path.join(extRoot, 'lib');
fs.mkdirSync(bundleDir, { recursive: true });
for (const f of files) {
  fs.copyFileSync(path.join(libDir, f), path.join(bundleDir, f));
}

console.log(`gen-stdlib: ${modules.length} modules, ` +
  `${modules.reduce((n, m) => n + m.symbols.length, 0)} symbols -> src/shared/stdlib.json`);
