/**
 * Workspace index: parses every .pooria file once and resolves cross-module
 * references (imports, record fields, stdlib members via the catalog).
 */

import * as fs from 'fs';
import * as path from 'path';
import {
  Analysis, SymbolInfo, ImportInfo, analyze, declIdOf, Occurrence,
} from './analyzer';
import stdlib from './stdlib.json';

export interface StdlibSymbol {
  name: string;
  kind: string;
  detail: string;
  doc?: string;
  params?: { name: string; type: string }[];
  ret?: string;
  fields?: { name: string; type: string }[];
}
export interface StdlibModule {
  name: string;
  /** path of the bundled copy inside the extension, if present */
  bundled?: string;
  /** module header comment from the library source, when present */
  doc?: string;
  symbols: StdlibSymbol[];
}

export const STDLIB: StdlibModule[] = (stdlib as { modules: StdlibModule[] }).modules;

export function stdlibModule(name: string): StdlibModule | undefined {
  return STDLIB.find((m) => m.name === name);
}

/** All stdlib symbols named `name` with their module. */
export function findStdlibMembers(name: string): { module: string; sym: StdlibSymbol }[] {
  const out: { module: string; sym: StdlibSymbol }[] = [];
  for (const m of STDLIB) {
    for (const s of m.symbols) {
      if (s.name === name) out.push({ module: m.name, sym: s });
    }
  }
  return out;
}

export interface FileEntry {
  uri: string;
  fsPath: string;
  text: string;
  analysis: Analysis;
}

export type ResolvedTarget =
  | { type: 'symbol'; uri: string; sym: SymbolInfo }
  | { type: 'prelude'; name: string }
  | { type: 'builtinType'; name: string }
  | { type: 'stdlib'; module: string; sym: StdlibSymbol }
  | { type: 'recordField'; uri: string; record: SymbolInfo; field: { name: string; type: string; line: number; col: number; start: number; end: number } };

export class WorkspaceIndex {
  private files = new Map<string, FileEntry>();
  private roots: string[] = [];

  setRoots(roots: string[]): void {
    this.roots = roots;
  }

  getRoots(): string[] {
    return this.roots;
  }

  all(): FileEntry[] {
    return [...this.files.values()];
  }

  get(uri: string): FileEntry | undefined {
    return this.files.get(uri);
  }

  update(uri: string, fsPath: string, text: string): void {
    this.files.set(uri, { uri, fsPath, text, analysis: analyze(uri, text) });
  }

  remove(uri: string): void {
    this.files.delete(uri);
  }

  clear(): void {
    this.files.clear();
  }

  /** Recursively scan roots for .pooria files (skips dot-dirs, node_modules, out). */
  scan(): void {
    const skip = new Set(['node_modules', '.git', '.vscode', 'out', 'dist', '.pooria-check']);
    const walk = (dir: string, depth: number): void => {
      if (depth > 12) return;
      let entries: fs.Dirent[];
      try {
        entries = fs.readdirSync(dir, { withFileTypes: true });
      } catch {
        return;
      }
      for (const e of entries) {
        if (e.name.startsWith('.') && e.name !== '.') continue;
        if (e.isDirectory()) {
          if (skip.has(e.name)) continue;
          walk(path.join(dir, e.name), depth + 1);
        } else if (e.isFile() && e.name.endsWith('.pooria')) {
          const fsPath = path.join(dir, e.name);
          const uri = pathToUri(fsPath);
          if (this.files.has(uri)) continue;
          try {
            const text = fs.readFileSync(fsPath, 'utf8');
            this.files.set(uri, { uri, fsPath, text, analysis: analyze(uri, text) });
          } catch {
            /* unreadable file: skip */
          }
        }
      }
    };
    for (const r of this.roots) walk(r, 0);
  }

  /**
   * Resolve `import` from the file at fromUri to a module:
   * stdlib by name, files by relative path.
   */
  resolveImport(
    imp: ImportInfo,
    fromUri: string,
    fromFsPath: string,
  ): { kind: 'stdlib'; module: StdlibModule } | { kind: 'file'; entry: FileEntry } | null {
    if (!imp.path) {
      const m = stdlibModule(imp.name);
      return m ? { kind: 'stdlib', module: m } : null;
    }
    const base = path.dirname(fromFsPath);
    let p = path.resolve(base, imp.path);
    if (!p.endsWith('.pooria')) p += '.pooria';
    const uri = pathToUri(p);
    const entry = this.files.get(uri);
    if (entry) return { kind: 'file', entry };
    return null;
  }

  /** Resolve a `Mod.member` occurrence. */
  resolveMember(a: Analysis, occ: Occurrence): ResolvedTarget | null {
    const r = occ.resolved;
    if (r.kind !== 'member') return null;
    const imp = a.imports[r.importIndex];
    if (!imp) return null;
    const from = this.files.get(a.uri);
    const fromFs = from ? from.fsPath : uriToPath(a.uri);
    const target = this.resolveImport(imp, a.uri, fromFs);
    if (!target) return null;
    if (target.kind === 'stdlib') {
      const sym = target.module.symbols.find((s) => s.name === r.member);
      return sym ? { type: 'stdlib', module: target.module.name, sym } : null;
    }
    const sym = target.entry.analysis.symbols.find((s) => s.name === r.member);
    return sym ? { type: 'symbol', uri: target.entry.uri, sym } : null;
  }

  /** Resolve an occurrence to a target (definition source). */
  resolve(a: Analysis, occ: Occurrence): ResolvedTarget | null {
    const r = occ.resolved;
    switch (r.kind) {
      case 'symbol': {
        const entry = this.files.get(a.uri);
        const sym = findByDeclId(entry?.analysis, r.declId) ?? findInScopes(a, r.declId);
        return sym ? { type: 'symbol', uri: a.uri, sym } : null;
      }
      case 'prelude':
        return { type: 'prelude', name: r.name };
      case 'module': {
        // definition of a module = its file or catalog entry
        const imp = a.imports[r.importIndex];
        if (!imp) return null;
        if (!imp.path) {
          const m = stdlibModule(imp.name);
          if (m) {
            return {
              type: 'stdlib',
              module: m.name,
              sym: { name: m.name, kind: 'module', detail: `module ${m.name}`,
                     ...(m.doc ? { doc: m.doc } : {}) },
            };
          }
          return null;
        }
        const from = this.files.get(a.uri);
        const target = this.resolveImport(imp, a.uri, from ? from.fsPath : uriToPath(a.uri));
        if (target && target.kind === 'file') {
          return {
            type: 'symbol',
            uri: target.entry.uri,
            sym: target.entry.analysis.symbols[0] ?? {
              name: imp.name, kind: 'module', uri: target.entry.uri,
              line: 0, col: 0, nameStart: 0, nameEnd: 0, detail: `module ${imp.name}`,
            },
          };
        }
        return null;
      }
      case 'member':
        return this.resolveMember(a, occ);
      case 'typeRef': {
        const entry = this.files.get(a.uri);
        const sym = entry?.analysis.symbols.find(
          (s) => s.kind === 'record' && s.name === r.name);
        if (sym) return { type: 'symbol', uri: a.uri, sym };
        // imported record type
        for (const imp of a.imports) {
          const target = this.resolveImport(imp, a.uri, entry ? entry.fsPath : uriToPath(a.uri));
          if (target && target.kind === 'file') {
            const s2 = target.entry.analysis.symbols.find(
              (x) => x.kind === 'record' && x.name === r.name);
            if (s2) return { type: 'symbol', uri: target.entry.uri, sym: s2 };
          }
        }
        return null;
      }
      case 'fieldLabel':
        return this.resolveField(a, r.recordName, r.member);
      case 'fieldAccess':
        return this.resolveFieldAccess(a, occ, r.receiver, r.member);
      default:
        return null;
    }
  }

  private resolveField(a: Analysis, recordName: string | undefined, member: string): ResolvedTarget | null {
    if (!recordName) return null;
    const entry = this.files.get(a.uri);
    let rec = entry?.analysis.symbols.find((s) => s.kind === 'record' && s.name === recordName);
    let uri = a.uri;
    if (!rec) {
      for (const imp of a.imports) {
        const target = this.resolveImport(imp, a.uri, entry ? entry.fsPath : uriToPath(a.uri));
        if (target && target.kind === 'file') {
          const s2 = target.entry.analysis.symbols.find(
            (x) => x.kind === 'record' && x.name === recordName);
          if (s2) { rec = s2; uri = target.entry.uri; break; }
        }
      }
    }
    if (!rec || !rec.fields) return null;
    const field = rec.fields.find((f) => f.name === member);
    return field ? { type: 'recordField', uri, record: rec, field } : null;
  }

  private resolveFieldAccess(
    a: Analysis, occ: Occurrence, receiver: string, member: string,
  ): ResolvedTarget | null {
    void occ;
    // find the receiver's declaration in this file
    const entry = this.files.get(a.uri);
    if (!entry) return null;
    const recvOcc = entry.analysis.occurrences.find(
      (o) => o.name === receiver && o.resolved.kind === 'symbol');
    if (!recvOcc || recvOcc.resolved.kind !== 'symbol') return null;
    const sym = findByDeclId(entry.analysis, recvOcc.resolved.declId);
    if (!sym) return null;
    const vt = sym.valueType;
    if (!vt) return null;
    // qualified: mod.Type
    if (vt.includes('.')) {
      const [modName, recName] = vt.split('.');
      const imp = a.imports.find((i) => i.name === modName);
      if (!imp) return null;
      const target = this.resolveImport(imp, a.uri, entry.fsPath);
      if (!target || target.kind !== 'file') return null;
      return this.resolveFieldIn(target.entry, recName, member);
    }
    return this.resolveFieldIn(entry, vt, member);
  }

  private resolveFieldIn(target: FileEntry, recordName: string, member: string): ResolvedTarget | null {
    const rec = target.analysis.symbols.find((s) => s.kind === 'record' && s.name === recordName);
    if (!rec || !rec.fields) return null;
    const field = rec.fields.find((f) => f.name === member);
    return field ? { type: 'recordField', uri: target.uri, record: rec, field } : null;
  }
}

function findByDeclId(a: Analysis | undefined, declId: string): SymbolInfo | undefined {
  if (!a) return undefined;
  const all = [...a.symbols, ...a.scopes.flatMap((s) => s.symbols)];
  return all.find((s) => declIdOf(s.uri, s.nameStart) === declId);
}

function findInScopes(a: Analysis, declId: string): SymbolInfo | undefined {
  return a.scopes.flatMap((s) => s.symbols)
    .find((s) => declIdOf(s.uri, s.nameStart) === declId);
}

/** Simple edit distance (for "did you mean" suggestions). */
export function editDistance(a: string, b: string): number {
  const m = a.length, n = b.length;
  if (m === 0) return n;
  if (n === 0) return m;
  let prev = Array.from({ length: n + 1 }, (_, j) => j);
  for (let i = 1; i <= m; i++) {
    const cur = [i];
    for (let j = 1; j <= n; j++) {
      cur[j] = Math.min(
        prev[j] + 1,
        cur[j - 1] + 1,
        prev[j - 1] + (a[i - 1] === b[j - 1] ? 0 : 1),
      );
    }
    prev = cur;
  }
  return prev[n];
}

/** fs path → file URI (POSIX + Windows safe). */
export function pathToUri(p: string): string {
  let norm = p.replace(/\\/g, '/');
  if (!norm.startsWith('/')) norm = '/' + norm;
  return 'file://' + norm.split('/').map((seg, i) =>
    (i === 0 ? seg : encodeURIComponent(seg))).join('/');
}

export function uriToPath(uri: string): string {
  let p = uri.replace(/^file:\/\//, '');
  p = p.split('/').map((seg, i) => (i === 0 ? seg : decodeURIComponent(seg))).join('/');
  if (/^\/[A-Za-z]:/.test(p)) p = p.slice(1); // Windows drive letter
  return p;
}
