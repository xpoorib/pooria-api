/**
 * Parsing of real `por check` output.
 *
 * Compiler diagnostic format (src/common.c diags_print):
 *   <file>:<line>:<col>: error: <message>
 * CLI-level failures:
 *   pooria: cannot read '<path>'
 * Success (stdout):
 *   <file>: OK (N module(s), M proto(s))
 */

export interface PorDiagnostic {
  file: string;
  line: number;   // 1-based (as reported by the compiler)
  col: number;    // 1-based
  severity: 'error' | 'warning';
  message: string;
}

const DIAG_RE = /^(.*):(\d+):(\d+): (error|warning): (.*)$/;

/**
 * Parse one line of compiler stderr. Returns null when the line is not a
 * diagnostic (e.g. progress output).
 */
export function parseDiagLine(line: string): PorDiagnostic | null {
  const m = line.match(DIAG_RE);
  if (!m) return null;
  return {
    file: m[1],
    line: parseInt(m[2], 10),
    col: parseInt(m[3], 10),
    severity: m[4] as 'error' | 'warning',
    message: m[5],
  };
}

export function parseDiagnostics(stderr: string): PorDiagnostic[] {
  const out: PorDiagnostic[] = [];
  for (const line of stderr.split(/\r?\n/)) {
    if (!line.trim()) continue;
    const d = parseDiagLine(line);
    if (d) out.push(d);
  }
  return out;
}

/** CLI-level failure such as `pooria: cannot read '...'`. */
export function parseCliError(stderr: string): string | null {
  const line = stderr.split(/\r?\n/).find((l) => l.startsWith('pooria: '));
  return line ? line.slice('pooria: '.length) : null;
}

export function isSuccessStdout(stdout: string): boolean {
  return /: OK \(\d+ module\(s\), \d+ proto\(s\)\)/.test(stdout);
}
