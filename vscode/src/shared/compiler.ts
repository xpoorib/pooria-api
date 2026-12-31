/**
 * Safe integration with the real `por` compiler CLI.
 *
 * Verified CLI syntax (spec §9 / src/cli.c):
 *   por version
 *   por check <file.pooria>
 *   por build <file.pooria> [-o out.pbc]
 *   por run <file.pooria> | <file.pbc>
 *   por dis <file.pooria> | <file.pbc>
 *
 * Security: processes are spawned with argument arrays (never a shell),
 * executable paths are validated, output is size-capped, timeouts and
 * cancellation kill the child, and environment variables are never logged.
 */

import { spawn, ChildProcess } from 'child_process';
import * as fs from 'fs';
import * as path from 'path';

export interface CompilerInfo {
  /** Executable path (absolute) or the bare command resolved from PATH. */
  path: string;
  version: string;
  /** How it was found. */
  source: 'config' | 'workspace' | 'path';
}

export interface RunResult {
  code: number | null;
  stdout: string;
  stderr: string;
  timedOut: boolean;
  killed: boolean;
  error?: string;
}

export interface CompilerConfig {
  /** user-configured absolute path (may be empty) */
  customPath: string;
  timeoutMs: number;
  workspaceRoots: string[];
}

const MAX_OUTPUT = 1_000_000; // bytes per stream

function isWindows(): boolean {
  return process.platform === 'win32';
}

function exeNames(): string[] {
  return isWindows() ? ['por.exe', 'por'] : ['por'];
}

function isExecutableFile(p: string): boolean {
  try {
    const st = fs.statSync(p);
    if (!st.isFile()) return false;
    if (isWindows()) return true;
    fs.accessSync(p, fs.constants.X_OK);
    return true;
  } catch {
    return false;
  }
}

/** Candidate executable paths, most specific first. */
export function candidatePaths(cfg: CompilerConfig): { path: string; source: CompilerInfo['source'] }[] {
  const out: { path: string; source: CompilerInfo['source'] }[] = [];
  if (cfg.customPath) {
    out.push({ path: cfg.customPath, source: 'config' });
  }
  for (const root of cfg.workspaceRoots) {
    for (const name of exeNames()) {
      const p = path.join(root, name);
      if (isExecutableFile(p)) out.push({ path: p, source: 'workspace' });
    }
  }
  // PATH lookup: let the OS resolve the bare command
  out.push({ path: exeNames()[0], source: 'path' });
  return out;
}

export function runProcess(
  bin: string,
  args: string[],
  opts: {
    cwd?: string;
    timeoutMs?: number;
    onChild?: (c: ChildProcess) => void;
    signal?: AbortSignal;
  } = {},
): Promise<RunResult> {
  return new Promise((resolve) => {
    let timedOut = false;
    let killed = false;
    let child: ChildProcess;
    try {
      child = spawn(bin, args, {
        cwd: opts.cwd,
        shell: false,
        windowsHide: true,
        stdio: ['ignore', 'pipe', 'pipe'],
      });
    } catch (err) {
      resolve({
        code: null, stdout: '', stderr: '', timedOut: false, killed: false,
        error: err instanceof Error ? err.message : String(err),
      });
      return;
    }
    opts.onChild?.(child);

    let stdout = '';
    let stderr = '';
    let outCap = false;
    child.stdout?.on('data', (d: Buffer) => {
      if (stdout.length < MAX_OUTPUT) stdout += d.toString('utf8');
      else outCap = true;
    });
    child.stderr?.on('data', (d: Buffer) => {
      if (stderr.length < MAX_OUTPUT) stderr += d.toString('utf8');
      else outCap = true;
    });

    const timer = setTimeout(() => {
      timedOut = true;
      child.kill('SIGTERM');
      setTimeout(() => { if (child.exitCode === null) child.kill('SIGKILL'); }, 2000);
    }, opts.timeoutMs ?? 10000);

    const onAbort = (): void => {
      killed = true;
      child.kill('SIGTERM');
      setTimeout(() => { if (child.exitCode === null) child.kill('SIGKILL'); }, 2000);
    };
    opts.signal?.addEventListener('abort', onAbort, { once: true });

    const finish = (r: Partial<RunResult>): void => {
      clearTimeout(timer);
      opts.signal?.removeEventListener('abort', onAbort);
      resolve({
        code: r.code ?? null,
        stdout, stderr,
        timedOut, killed,
        ...(outCap ? { error: 'compiler output truncated' } : {}),
        ...r,
      });
    };

    child.on('error', (err) => {
      finish({ code: null, error: err.message });
    });
    child.on('close', (code) => {
      finish({ code });
    });
  });
}

/** Locate the compiler: config → workspace → PATH. Verifies with `por version`. */
export async function locateCompiler(cfg: CompilerConfig): Promise<CompilerInfo | null> {
  for (const cand of candidatePaths(cfg)) {
    const res = await runProcess(cand.path, ['version'], {
      timeoutMs: Math.min(cfg.timeoutMs, 5000),
    });
    if (res.error || res.code !== 0) continue;
    const m = res.stdout.trim().match(/^pooria\s+(\S+)/);
    if (m) return { path: cand.path, version: m[1], source: cand.source };
  }
  return null;
}
