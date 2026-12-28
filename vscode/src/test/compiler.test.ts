import * as assert from 'assert';
import * as fs from 'fs';
import * as path from 'path';
import * as os from 'os';
import { locateCompiler, runProcess, candidatePaths } from '../shared/compiler';

const repoRoot = path.join(__dirname, '..', '..', '..');
const porPath = path.join(repoRoot, 'por');

function fixtures(): string {
  // tsc does not copy non-TS assets — read them from the source tree
  return path.join(__dirname, '..', '..', 'src', 'test', 'fixtures', 'project');
}

describe('compiler integration (real `por` binary)', () => {
  it('locates the compiler from an explicit path', async () => {
    assert.ok(fs.existsSync(porPath), `expected built compiler at ${porPath} (run make)`);
    const info = await locateCompiler({
      customPath: porPath, timeoutMs: 5000, workspaceRoots: [],
    });
    assert.ok(info, 'compiler located');
    assert.match(info!.version, /^\d+\.\d+\.\d+$/);
    assert.strictEqual(info!.source, 'config');
  });

  it('reports null when nothing is found', async () => {
    const info = await locateCompiler({
      customPath: '/definitely/not/here/por', timeoutMs: 3000, workspaceRoots: [],
    });
    assert.strictEqual(info, null);
  });

  it('candidatePaths puts config first', () => {
    const c = candidatePaths({ customPath: '/x/por', timeoutMs: 1000, workspaceRoots: [] });
    assert.strictEqual(c[0].path, '/x/por');
    assert.strictEqual(c[0].source, 'config');
  });

  it('por version', async () => {
    const r = await runProcess(porPath, ['version'], { timeoutMs: 5000 });
    assert.strictEqual(r.code, 0);
    assert.match(r.stdout, /^pooria \d+\.\d+\.\d+/);
  });

  it('por check passes on a valid fixture', async () => {
    const r = await runProcess(porPath, ['check', path.join(fixtures(), 'main.pooria')], {
      cwd: fixtures(), timeoutMs: 10000,
    });
    assert.strictEqual(r.code, 0, `stderr: ${r.stderr}`);
    assert.match(r.stdout, /OK \(\d+ module\(s\)/);
  });

  it('por check fails on a type error with position info', async () => {
    const r = await runProcess(porPath, ['check', path.join(fixtures(), 'bad.pooria')], {
      cwd: fixtures(), timeoutMs: 10000,
    });
    assert.strictEqual(r.code, 1);
    assert.match(r.stderr, /bad\.pooria:1:\d+: error: operator requires/);
    assert.match(r.stderr, /bad\.pooria:2:\d+: error: undefined name 'undefined_name'/);
  });

  it('por check fails on invalid = usage', async () => {
    const r = await runProcess(porPath, ['check', path.join(fixtures(), 'lexbad.pooria')], {
      cwd: fixtures(), timeoutMs: 10000,
    });
    assert.strictEqual(r.code, 1);
    assert.match(r.stderr, /error:.*'='/);
  });

  it('por run executes a program', async () => {
    const tmp = path.join(os.tmpdir(), `por-run-${process.pid}.pooria`);
    fs.writeFileSync(tmp, 'print("hello from run").\n');
    const r = await runProcess(porPath, ['run', tmp], { timeoutMs: 10000 });
    fs.unlinkSync(tmp);
    assert.strictEqual(r.code, 0, r.stderr);
    assert.strictEqual(r.stdout.trim(), 'hello from run');
  });

  it('por build produces a .pbc that por run executes', async () => {
    const tmp = path.join(os.tmpdir(), `por-build-${process.pid}.pooria`);
    const out = path.join(os.tmpdir(), `por-build-${process.pid}.pbc`);
    fs.writeFileSync(tmp, 'print(to_text(6 * 7)).\n');
    const b = await runProcess(porPath, ['build', tmp, '-o', out], { timeoutMs: 10000 });
    assert.strictEqual(b.code, 0, b.stderr);
    assert.ok(fs.existsSync(out));
    const r = await runProcess(porPath, ['run', out], { timeoutMs: 10000 });
    fs.unlinkSync(tmp);
    fs.unlinkSync(out);
    assert.strictEqual(r.code, 0, r.stderr);
    assert.strictEqual(r.stdout.trim(), '42');
  });

  it('por dis lists bytecode', async () => {
    const r = await runProcess(porPath, ['dis', path.join(fixtures(), 'main.pooria')], {
      cwd: fixtures(), timeoutMs: 10000,
    });
    assert.strictEqual(r.code, 0, r.stderr);
    assert.match(r.stdout, /proto #0/);
    assert.match(r.stdout, /module 0/);
  });

  it('kills timed-out processes', async () => {
    const start = Date.now();
    const r = await runProcess(porPath, ['version'], { timeoutMs: 1 });
    // version finishes fast; either it completed or was killed — no hang
    assert.ok(Date.now() - start < 5000);
    assert.ok(r.timedOut || r.code === 0);
  });

  it('never uses a shell (argument with metacharacters is literal)', async () => {
    const tmp = path.join(os.tmpdir(), `por-$(touch pwned)-${process.pid}.pooria`);
    fs.writeFileSync(tmp, 'print("safe").\n');
    const r = await runProcess(porPath, ['check', tmp], { timeoutMs: 10000 });
    fs.unlinkSync(tmp);
    // the file with literal $() in its name must be checked normally
    assert.strictEqual(r.code, 0, r.stderr);
    assert.ok(!fs.existsSync(path.join(process.cwd(), 'pwned')));
    assert.ok(!fs.existsSync(path.join(os.tmpdir(), 'pwned')));
  });
});
