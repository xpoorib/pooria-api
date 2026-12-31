/**
 * End-to-end LSP test: spawns the real language server process, speaks
 * JSON-RPC over stdio, and exercises initialize, diagnostics (real `por
 * compiler), completion, hover, definition, references, rename, symbols,
 * semantic tokens and formatting against fixture files.
 */

import * as assert from 'assert';
import * as fs from 'fs';
import { spawn, ChildProcess } from 'child_process';
import * as path from 'path';
import * as os from 'os';
import { pathToUri } from '../shared/workspaceIndex';
import { runProcess } from '../shared/compiler';

const repoRoot = path.join(__dirname, '..', '..', '..');
const serverPath = path.join(repoRoot, 'vscode', 'out', 'server', 'server.js');
const porPath = path.join(repoRoot, 'por');
// tsc does not copy assets — read fixtures from the source tree
const fixtures = path.join(__dirname, '..', '..', 'src', 'test', 'fixtures', 'project');

interface Msg { jsonrpc: string; id?: number; method?: string; params?: any; result?: any; error?: any; }

class LspClient {
  private proc: ChildProcess;
  private buf = Buffer.alloc(0);
  private nextId = 1;
  private pending = new Map<number, { resolve: (m: Msg) => void; reject: (e: Error) => void }>();
  private notifications: Msg[] = [];
  private diagnostics = new Map<string, any[]>();

  constructor() {
    this.proc = spawn(process.execPath, [serverPath, '--stdio'], {
      stdio: ['pipe', 'pipe', 'pipe'],
      cwd: repoRoot,
    });
    this.proc.stdout!.on('data', (d: Buffer) => this.onData(d));
    this.proc.stderr!.on('data', (d: Buffer) => {
      // surface server logs in test failures
      process.stderr.write(`[server] ${d.toString()}`);
    });
  }

  private onData(d: Buffer): void {
    this.buf = Buffer.concat([this.buf, d]);
    for (;;) {
      const headerEnd = this.buf.indexOf('\r\n\r\n');
      if (headerEnd < 0) return;
      const header = this.buf.slice(0, headerEnd).toString('utf8');
      const m = header.match(/Content-Length: (\d+)/i);
      if (!m) { this.buf = this.buf.slice(headerEnd + 4); continue; }
      const len = parseInt(m[1], 10);
      const bodyStart = headerEnd + 4;
      if (this.buf.length < bodyStart + len) return;
      const body = this.buf.slice(bodyStart, bodyStart + len).toString('utf8');
      this.buf = this.buf.slice(bodyStart + len);
      let msg: Msg;
      try { msg = JSON.parse(body); } catch { continue; }
      if (msg.id !== undefined && msg.method === undefined) {
        const p = this.pending.get(msg.id);
        if (p) { this.pending.delete(msg.id); p.resolve(msg); }
      } else if (msg.method === 'textDocument/publishDiagnostics') {
        this.diagnostics.set(msg.params.uri, msg.params.diagnostics);
        this.notifications.push(msg);
      } else if (msg.method !== undefined) {
        this.notifications.push(msg);
        if (msg.method === 'window/logMessage') {
          process.stderr.write(`[srvlog] ${msg.params.message}\n`);
        }
      }
    }
  }

  send(method: string, params: any): void {
    const body = JSON.stringify({ jsonrpc: '2.0', method, params });
    this.proc.stdin!.write(`Content-Length: ${Buffer.byteLength(body)}\r\n\r\n${body}`);
  }

  request(method: string, params: any): Promise<Msg> {
    const id = this.nextId++;
    const body = JSON.stringify({ jsonrpc: '2.0', id, method, params });
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.proc.stdin!.write(`Content-Length: ${Buffer.byteLength(body)}\r\n\r\n${body}`);
      setTimeout(() => {
        if (this.pending.has(id)) {
          this.pending.delete(id);
          reject(new Error(`timeout waiting for ${method}`));
        }
      }, 15000);
    });
  }

  async waitForDiagnostics(uri: string, predicate: (d: any[]) => boolean, ms = 15000): Promise<any[]> {
    const start = Date.now();
    for (;;) {
      const d = this.diagnostics.get(uri);
      if (d && predicate(d)) return d;
      if (Date.now() - start > ms) {
        throw new Error(`timeout waiting for diagnostics for ${uri}; last=${JSON.stringify(d)}`);
      }
      await new Promise((r) => setTimeout(r, 100));
    }
  }

  async shutdown(): Promise<void> {
    try {
      await this.request('shutdown', null);
      this.send('exit', null);
    } catch { /* ignore */ }
    await new Promise<void>((resolve) => {
      const t = setTimeout(() => { this.proc.kill('SIGKILL'); resolve(); }, 3000);
      this.proc.on('close', () => { clearTimeout(t); resolve(); });
    });
  }
}

function uriOf(file: string): string {
  return pathToUri(path.join(fixtures, file));
}

describe('language server (LSP integration)', function () {
  this.timeout(60000);
  let client: LspClient;

  before(async () => {
    client = new LspClient();
    const init = await client.request('initialize', {
      processId: process.pid,
      rootUri: pathToUri(fixtures),
      capabilities: {},
      workspaceFolders: [{ uri: pathToUri(fixtures), name: 'fixtures' }],
    });
    assert.ok(init.result, `initialize failed: ${JSON.stringify(init.error)}`);
    assert.ok(init.result.capabilities.textDocumentSync !== undefined);
    assert.ok(init.result.capabilities.completionProvider);
    assert.ok(init.result.capabilities.hoverProvider);
    assert.ok(init.result.capabilities.definitionProvider);
    assert.ok(init.result.capabilities.renameProvider);
    assert.ok(init.result.capabilities.semanticTokensProvider);
    assert.ok(init.result.capabilities.documentFormattingProvider);
    client.send('initialized', {});
    client.send('workspace/didChangeConfiguration', {
      settings: {
        pooria: {
          compiler: { path: porPath },
          check: { onType: true, debounceMs: 200, onSave: true, timeoutMs: 10000 },
          format: { enabled: true, indentSize: 2 },
        },
      },
    });
    await new Promise((r) => setTimeout(r, 400)); // let config + compiler discovery settle
  });

  after(async () => {
    await client.shutdown();
  });

  it('publishes real compiler diagnostics for a broken file', async () => {
    const uri = uriOf('bad.pooria');
    client.send('textDocument/didOpen', {
      textDocument: { uri, languageId: 'pooria', version: 1,
        text: fs.readFileSync(path.join(fixtures, 'bad.pooria'), 'utf8') },
    });
    const diags = await client.waitForDiagnostics(uri, (d) => d.length >= 1);
    assert.ok(diags.length >= 2, `expected 2 diagnostics, got ${JSON.stringify(diags)}`);
    const msgs = diags.map((d) => d.message).join('\n');
    assert.match(msgs, /operator requires two Int or two Num/);
    assert.match(msgs, /undefined name 'undefined_name'/);
    // accurate 0-based positions: error on line 1 (0-based) of the file
    const undef = diags.find((d) => d.message.includes('undefined name'));
    assert.strictEqual(undef.range.start.line, 1);
    assert.strictEqual(undef.severity, 1, 'severity Error');
    assert.strictEqual(undef.source, 'por');
  });

  it('clears diagnostics when the document is fixed', async () => {
    const uri = uriOf('bad.pooria');
    client.send('textDocument/didChange', {
      textDocument: { uri, version: 2 },
      contentChanges: [{ text: 'print("fine").\n' }],
    });
    const diags = await client.waitForDiagnostics(uri, (d) => d.length === 0);
    assert.deepStrictEqual(diags, []);
  });

  it('reports no errors for a valid multi-file program', async () => {
    const uri = uriOf('main.pooria');
    client.send('textDocument/didOpen', {
      textDocument: { uri, languageId: 'pooria', version: 1,
        text: fs.readFileSync(path.join(fixtures, 'main.pooria'), 'utf8') },
    });
    const diags = await client.waitForDiagnostics(uri, (d) => Array.isArray(d) && d.length === 0);
    assert.deepStrictEqual(diags, []);
  });

  it('reports invalid = usage from the real compiler', async () => {
    const uri = uriOf('lexbad.pooria');
    client.send('textDocument/didOpen', {
      textDocument: { uri, languageId: 'pooria', version: 1,
        text: fs.readFileSync(path.join(fixtures, 'lexbad.pooria'), 'utf8') },
    });
    const diags = await client.waitForDiagnostics(uri, (d) => d.length >= 1);
    assert.match(diags[0].message, /'='/);
    assert.strictEqual(diags[0].source, 'por');
  });

  it('falls back to lexer diagnostics when no compiler is configured', async () => {
    client.send('workspace/didChangeConfiguration', {
      settings: { pooria: { compiler: { path: '/nonexistent/por-binary' },
                            check: { onType: true, debounceMs: 100, onSave: true } } },
    });
    await new Promise((r) => setTimeout(r, 600)); // let discovery fail
    const uri = uriOf('noc.pooria');
    client.send('textDocument/didOpen', {
      textDocument: { uri, languageId: 'pooria', version: 1,
        text: 'let y be 1 = 2.\n' },
    });
    const diags = await client.waitForDiagnostics(uri, (d) => d.length >= 1);
    // restore the compiler for the remaining tests (before any assertion can
    // skip this)
    client.send('workspace/didChangeConfiguration', {
      settings: { pooria: { compiler: { path: porPath },
                            check: { onType: true, debounceMs: 200, onSave: true } } },
    });
    await new Promise((r) => setTimeout(r, 700));
    assert.match(diags[0].message, /no '=' operator/);
    assert.strictEqual(diags[0].source, 'pooria', 'lexer diagnostics source');
  });

  it('completes modules after `use `', async () => {
    const uri = uriOf('main.pooria');
    const res = await client.request('textDocument/completion', {
      textDocument: { uri },
      position: { line: 0, character: 4 }, // after "use "
    });
    const items = res.result.items ?? res.result;
    const labels = items.map((i: any) => i.label);
    assert.ok(labels.includes('Math'), `Math in ${labels.slice(0, 10)}`);
    assert.ok(labels.includes('Strings'));
    assert.ok(labels.includes('"helpers"'), 'workspace module offered');
  });

  it('completes module members after `Qualifier.`', async () => {
    const uri = uriOf('mathuse.pooria');
    const text = 'use Math.\nMath.\n';
    client.send('textDocument/didOpen', {
      textDocument: { uri, languageId: 'pooria', version: 1, text },
    });
    await client.waitForDiagnostics(uri, () => true, 10000);
    const res = await client.request('textDocument/completion', {
      textDocument: { uri },
      position: { line: 1, character: 5 }, // after "Math."
    });
    const items = res.result.items ?? res.result;
    const labels = items.map((i: any) => i.label);
    assert.ok(labels.includes('sqrt'), `sqrt in ${labels.slice(0, 20)}`);
    const sqrt = items.find((i: any) => i.label === 'sqrt');
    assert.match(sqrt.detail, /Math/);
  });

  it('completes keywords and prelude in expression position', async () => {
    const uri = uriOf('main.pooria');
    const res = await client.request('textDocument/completion', {
      textDocument: { uri },
      position: { line: 4, character: 0 }, // empty area of main.pooria
    });
    const items = res.result.items ?? res.result;
    const labels = items.map((i: any) => i.label);
    assert.ok(labels.includes('while'));
    assert.ok(labels.includes('print'));
    assert.ok(labels.includes('Int'));
    assert.ok(labels.includes('Point'), 'imported record type visible (bare types are legal)');
  });

  it('hovers a function with its signature and doc', async () => {
    const uri = uriOf('main.pooria');
    // find `triple` in "print(to_text(triple(4)))." — line 3
    const text = fs.readFileSync(path.join(fixtures, 'main.pooria'), 'utf8');
    const lines = text.split('\n');
    const line = lines.findIndex((l) => l.includes('triple('));
    const col = lines[line].indexOf('triple');
    const res = await client.request('textDocument/hover', {
      textDocument: { uri },
      position: { line, character: col + 1 },
    });
    assert.ok(res.result, 'hover result');
    const value = res.result.contents.value ?? res.result.contents;
    assert.match(value, /function triple\(n as Int\) as Int/);
    assert.match(value, /Triple an integer/);
  });

  it('goes to definition across files', async () => {
    const uri = uriOf('main.pooria');
    const text = fs.readFileSync(path.join(fixtures, 'main.pooria'), 'utf8');
    const lines = text.split('\n');
    const line = lines.findIndex((l) => l.includes('triple('));
    const col = lines[line].indexOf('triple');
    const res = await client.request('textDocument/definition', {
      textDocument: { uri },
      position: { line, character: col + 1 },
    });
    assert.ok(res.result, 'definition result');
    const loc = Array.isArray(res.result) ? res.result[0] : res.result;
    assert.strictEqual(loc.uri, uriOf('helpers.pooria'));
    assert.strictEqual(loc.range.start.line, 3); // `function triple` is on line 3
  });

  it('finds references across files', async () => {
    const uri = uriOf('main.pooria');
    const text = fs.readFileSync(path.join(fixtures, 'main.pooria'), 'utf8');
    const lines = text.split('\n');
    const line = lines.findIndex((l) => l.includes('triple('));
    const col = lines[line].indexOf('triple');
    const res = await client.request('textDocument/references', {
      textDocument: { uri },
      position: { line, character: col + 1 },
      context: { includeDeclaration: true },
    });
    const locs = res.result as any[];
    const uris = new Set(locs.map((l) => l.uri));
    assert.ok(uris.has(uriOf('helpers.pooria')), 'declaration');
    assert.ok(uris.has(uriOf('main.pooria')), 'use site');
    assert.ok(locs.length >= 2, `got ${locs.length}`);
  });

  it('renames a symbol across files', async () => {
    const uri = uriOf('main.pooria');
    const text = fs.readFileSync(path.join(fixtures, 'main.pooria'), 'utf8');
    const lines = text.split('\n');
    const line = lines.findIndex((l) => l.includes('triple('));
    const col = lines[line].indexOf('triple');
    const res = await client.request('textDocument/rename', {
      textDocument: { uri },
      position: { line, character: col + 1 },
      newName: 'triple3',
    });
    assert.ok(res.result, 'rename result');
    const changes = res.result.changes;
    assert.ok(changes[uriOf('helpers.pooria')], 'helpers changed');
    assert.ok(changes[uriOf('main.pooria')], 'main changed');
    const helperEdit = changes[uriOf('helpers.pooria')].find((e: any) => e.newText === 'triple3');
    assert.ok(helperEdit, 'declaration renamed');
  });

  it('refuses to rename prelude functions', async () => {
    const uri = uriOf('main.pooria');
    const text = fs.readFileSync(path.join(fixtures, 'main.pooria'), 'utf8');
    const lines = text.split('\n');
    const line = lines.findIndex((l) => l.includes('print('));
    const col = lines[line].indexOf('print');
    const res = await client.request('textDocument/rename', {
      textDocument: { uri },
      position: { line, character: col + 1 },
      newName: 'println',
    });
    assert.strictEqual(res.result ?? null, null, 'prelude rename rejected');
  });

  it('returns document symbols', async () => {
    const uri = uriOf('main.pooria');
    const res = await client.request('textDocument/documentSymbol', {
      textDocument: { uri },
    });
    const names = (res.result as any[]).map((s) => s.name);
    assert.ok(names.includes('origin'), `symbols: ${names}`);
  });

  it('returns workspace symbols', async () => {
    const res = await client.request('workspace/symbol', { query: 'triple' });
    const items = res.result as any[];
    assert.ok(items.some((i) => i.name === 'triple'), JSON.stringify(items));
  });

  it('provides signature help at a call site', async () => {
    const uri = uriOf('mathuse.pooria');
    const text = 'use Math.\nMath.sqrt(4.0).\n';
    client.send('textDocument/didChange', {
      textDocument: { uri, version: 3 },
      contentChanges: [{ text }],
    });
    await new Promise((r) => setTimeout(r, 500));
    const res = await client.request('textDocument/signatureHelp', {
      textDocument: { uri },
      position: { line: 1, character: 11 }, // inside sqrt(...)
    });
    assert.ok(res.result, 'signature result');
    assert.match(res.result.signatures[0].label, /sqrt/);
  });

  it('produces semantic tokens', async () => {
    const uri = uriOf('main.pooria');
    const res = await client.request('textDocument/semanticTokens/full', {
      textDocument: { uri },
    });
    const data = res.result.data as number[];
    assert.ok(data.length >= 4, `token data length ${data.length}`);
    assert.strictEqual(data.length % 4, 0);
  });

  it('formats a document', async () => {
    const uri = uriOf('messy.pooria');
    const messy = 'function f() as Void\nif true then\nprint(1).\nend\nend\n';
    client.send('textDocument/didOpen', {
      textDocument: { uri, languageId: 'pooria', version: 1, text: messy },
    });
    await new Promise((r) => setTimeout(r, 300));
    const res = await client.request('textDocument/formatting', {
      textDocument: { uri },
      options: { tabSize: 2, insertSpaces: true },
    });
    const edits = res.result as any[];
    assert.strictEqual(edits.length, 1, 'one full-document edit');
    const formatted = edits[0].newText;
    assert.strictEqual(formatted,
      'function f() as Void\n  if true then\n    print(1).\n  end\nend\n');
  });

  it('produces document highlights for a local symbol', async () => {
    const uri = uriOf('main.pooria');
    const text = fs.readFileSync(path.join(fixtures, 'main.pooria'), 'utf8');
    const lines = text.split('\n');
    const line = lines.findIndex((l) => l.startsWith('let origin'));
    const col = lines[line].indexOf('origin');
    const res = await client.request('textDocument/documentHighlight', {
      textDocument: { uri },
      position: { line, character: col + 1 },
    });
    const highs = res.result as any[];
    assert.ok(highs.length >= 2, `highlights: ${highs.length}`);
  });

  it('goes to definition for a stdlib member into the bundled library', async () => {
    const uri = uriOf('mathdef.pooria');
    const text = 'use Math.\nprint(Math.sqrt(4.0)).\n';
    client.send('textDocument/didOpen', {
      textDocument: { uri, languageId: 'pooria', version: 1, text },
    });
    await new Promise((r) => setTimeout(r, 500));
    const res = await client.request('textDocument/definition', {
      textDocument: { uri },
      position: { line: 1, character: 11 }, // on `sqrt`
    });
    const loc = Array.isArray(res.result) ? res.result[0] : res.result;
    assert.ok(loc, 'definition for Math.sqrt');
    assert.ok(loc.uri.endsWith('/vscode/lib/Math.pooria'),
      `bundled library target, got ${loc.uri}`);
    assert.strictEqual(loc.range.start.line >= 0, true);
  });

  it('provides quickfix: add missing use for a workspace module qualifier', async () => {
    const uri = uriOf('wqf.pooria');
    const text = 'print(to_text(helpers.triple(4))).\n';
    client.send('textDocument/didOpen', {
      textDocument: { uri, languageId: 'pooria', version: 1, text },
    });
    const diags = await client.waitForDiagnostics(uri, (d) => d.length >= 1);
    const undef = diags.find((d) => d.message.includes("undefined name 'helpers'"));
    assert.ok(undef, `expected undefined helpers: ${JSON.stringify(diags)}`);
    const res = await client.request('textDocument/codeAction', {
      textDocument: { uri },
      range: undef.range,
      context: { diagnostics: [undef] },
    });
    const actions = res.result as any[];
    const add = actions.find((a) => a.title.includes('use "helpers"'));
    assert.ok(add, `actions: ${JSON.stringify(actions.map((a) => a.title))}`);
    const edits = add.edit.changes[uri];
    assert.ok(edits.some((e: any) => e.newText === 'use "helpers".\n'),
      `quickfix must use the extensionless module path: ${JSON.stringify(edits)}`);
    // the fixed program must compile
    const fixed = 'use "helpers".\n' + text;
    const tmp = path.join(os.tmpdir(), `wqf-${process.pid}.pooria`);
    fs.writeFileSync(tmp, fixed, 'utf8');
    const helpersDst = path.join(path.dirname(tmp), 'helpers.pooria');
    fs.copyFileSync(path.join(fixtures, 'helpers.pooria'), helpersDst);
    const r = await runProcess(path.join(repoRoot, 'por'), ['check', tmp], { timeoutMs: 10000 });
    fs.unlinkSync(tmp);
    fs.unlinkSync(helpersDst);
    assert.strictEqual(r.code, 0, `fixed program must compile: ${r.stderr}`);
  });

  it('provides quickfix: add missing use for a stdlib function', async () => {
    const uri = uriOf('quickfix.pooria');
    const text = 'print(to_text(sqrt(4.0))).\n';
    client.send('textDocument/didOpen', {
      textDocument: { uri, languageId: 'pooria', version: 1, text },
    });
    const diags = await client.waitForDiagnostics(uri, (d) => d.length >= 1);
    const undef = diags.find((d) => d.message.includes("undefined name 'sqrt'"));
    assert.ok(undef, `no undefined diagnostic: ${JSON.stringify(diags)}`);
    const res = await client.request('textDocument/codeAction', {
      textDocument: { uri },
      range: undef.range,
      context: { diagnostics: [undef] },
    });
    const actions = res.result as any[];
    const add = actions.find((a) => a.title.includes('Math'));
    assert.ok(add, `actions: ${JSON.stringify(actions.map((a) => a.title))}`);
    const edits = add.edit.changes[uri];
    assert.ok(edits.some((e: any) => e.newText === 'use Math.\n'), 'adds the use');
    assert.ok(edits.some((e: any) => e.newText === 'Math.sqrt'), 'qualifies the call');
    // and the result must compile
    const applied = 'use Math.\n' + text.replace('sqrt(', 'Math.sqrt(');
    const tmp = path.join(os.tmpdir(), `qf-${process.pid}.pooria`);
    fs.writeFileSync(tmp, applied, 'utf8');
    const r = await runProcess(path.join(repoRoot, 'por'), ['check', tmp], { timeoutMs: 10000 });
    fs.unlinkSync(tmp);
    assert.strictEqual(r.code, 0, `quickfix output must compile: ${r.stderr}`);
  });
});
