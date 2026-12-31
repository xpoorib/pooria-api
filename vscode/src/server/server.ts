/**
 * POORIA Language Server (LSP).
 *
 * Diagnostics come exclusively from the real `por` compiler (check-on-type
 * via a same-directory temporary file, plus check-on-save and manual check).
 * Navigation/completion/hover features use the shared structural analyzer —
 * they are extension-local analysis, not compiler verification (documented
 * in the README).
 */

import {
  createConnection,
  TextDocuments,
  ProposedFeatures,
  InitializeParams,
  TextDocumentSyncKind,
  Diagnostic,
  DiagnosticSeverity,
  Range,
  Position,
  CompletionItem,
  CompletionItemKind,
  CompletionParams,
  Hover,
  MarkupContent,
  DefinitionParams,
  Location,
  ReferenceParams,
  DocumentSymbol,
  SymbolKind,
  WorkspaceSymbolParams,
  SymbolInformation,
  RenameParams,
  WorkspaceEdit,
  SignatureHelpParams,
  SignatureHelp,
  SignatureInformation,
  DocumentHighlight,
  DocumentHighlightKind,
  DocumentHighlightParams,
  CodeAction,
  CodeActionParams,
  TextEdit,
  DocumentFormattingParams,
  SemanticTokens,
  DidChangeConfigurationParams,
} from 'vscode-languageserver/node';
import { TextDocument } from 'vscode-languageserver-textdocument';
import * as fs from 'fs';
import * as path from 'path';

import { analyze, Analysis, Occurrence, visibleSymbols } from '../shared/analyzer';
import {
  WorkspaceIndex, STDLIB, stdlibModule, findStdlibMembers, editDistance,
  uriToPath, pathToUri, ResolvedTarget,
} from '../shared/workspaceIndex';
import {
  locateCompiler, runProcess, CompilerInfo, CompilerConfig,
} from '../shared/compiler';
import {
  parseDiagnostics, parseCliError,
} from '../shared/diagnostics';
import { formatPoria } from '../shared/formatter';
import { semanticTokensFull, SEMANTIC_TOKEN_TYPES } from '../shared/semanticTokens';
import { PRELUDE_ENTRIES, preludeEntry, BUILTIN_TYPE_DOCS } from '../shared/prelude';
import { KEYWORDS, BUILTIN_TYPES } from '../shared/lexer';

const connection = createConnection(ProposedFeatures.all);
const documents = new TextDocuments(TextDocument);

const index = new WorkspaceIndex();

interface ServerConfig {
  compilerPath: string;
  checkOnSave: boolean;
  checkOnType: boolean;
  debounceMs: number;
  timeoutMs: number;
  formatEnabled: boolean;
  indentSize: number;
}
let cfg: ServerConfig = {
  compilerPath: '',
  checkOnSave: true,
  checkOnType: true,
  debounceMs: 1000,
  timeoutMs: 10000,
  formatEnabled: true,
  indentSize: 2,
};

let compiler: CompilerInfo | null = null;
let compilerNoticeShown = false;

// per-document validation state
const debounceTimers = new Map<string, NodeJS.Timeout>();
const runningProcs = new Map<string, AbortController>();
const lastPublished = new Map<string, Set<string>>(); // uri → diagnostic keys
const tempFiles = new Set<string>();

function compilerConfig(): CompilerConfig {
  return {
    customPath: cfg.compilerPath,
    timeoutMs: cfg.timeoutMs,
    workspaceRoots: index.getRoots(),
  };
}

let lastLookup: { path: string; at: number } | null = null;

async function refreshCompiler(): Promise<void> {
  const want = compilerConfig().customPath;
  const now = Date.now();
  // a failed lookup for the same path within 5s is not worth repeating on
  // every keystroke (config changes bypass this because the path differs)
  if (!compiler && lastLookup && lastLookup.path === want && now - lastLookup.at < 5000) {
    return;
  }
  lastLookup = { path: want, at: now };
  compiler = await locateCompiler(compilerConfig());
  if (compiler) {
    connection.console.log(`pooria: compiler found at ${compiler.path} (${compiler.version}, ${compiler.source})`);
  } else {
    connection.console.warn('pooria: compiler `por` not found — diagnostics disabled');
    if (!compilerNoticeShown) {
      compilerNoticeShown = true;
      void connection.window.showWarningMessage(
        'POORIA: compiler `por` not found. Set "pooria.compiler.path" or add `por` to PATH. ' +
        'Syntax (lexer) diagnostics are still shown.',
      );
    }
  }
}

// ---- initialization -------------------------------------------------------

connection.onInitialize((params: InitializeParams) => {
  const roots: string[] = [];
  if (params.workspaceFolders?.length) {
    for (const f of params.workspaceFolders) roots.push(uriToPath(f.uri));
  } else if (params.rootUri) {
    roots.push(uriToPath(params.rootUri));
  }
  index.setRoots(roots);
  return {
    capabilities: {
      textDocumentSync: TextDocumentSyncKind.Incremental,
      completionProvider: {
        triggerCharacters: ['.', ' '],
        resolveProvider: false,
      },
      hoverProvider: true,
      definitionProvider: true,
      referencesProvider: true,
      documentSymbolProvider: true,
      workspaceSymbolProvider: true,
      renameProvider: { prepareProvider: false },
      signatureHelpProvider: { triggerCharacters: ['(', ','] },
      documentHighlightProvider: true,
      codeActionProvider: {
        codeActionKinds: ['quickfix'],
      },
      documentFormattingProvider: true,
      semanticTokensProvider: {
        legend: { tokenTypes: [...SEMANTIC_TOKEN_TYPES], tokenModifiers: [] },
        full: true,
      },
      workspace: {
        workspaceFolders: { supported: true },
      },
    },
  };
});

connection.onInitialized(() => {
  index.scan();
  void refreshCompiler();
});

connection.onDidChangeConfiguration((params: DidChangeConfigurationParams) => {
  // eslint-disable-next-line @typescript-eslint/no-explicit-any
  const settings = (params.settings ?? {}) as any;
  const c = settings.pooria ?? {};
  const prevPath = cfg.compilerPath;
  cfg = {
    compilerPath: String(c.compiler?.path ?? ''),
    checkOnSave: c.check?.onSave !== false,
    checkOnType: c.check?.onType !== false,
    debounceMs: Number(c.check?.debounceMs ?? 1000),
    timeoutMs: Number(c.check?.timeoutMs ?? 10000),
    formatEnabled: c.format?.enabled !== false,
    indentSize: Number(c.format?.indentSize ?? 2),
  };
  connection.console.log(`pooria: config changed path '${prevPath}' -> '${cfg.compilerPath}'`);
  if (cfg.compilerPath !== prevPath) void refreshCompiler();
  for (const doc of documents.all()) validate(doc, cfg.checkOnType);
});

// ---- document events ------------------------------------------------------

documents.onDidOpen((e) => {
  validate(e.document, cfg.checkOnType);
});
documents.onDidChangeContent((e) => {
  // keep the index fresh for open documents (navigation needs current text)
  const uri = e.document.uri;
  const p = uriToPath(uri);
  index.update(uri, p, e.document.getText());
  if (cfg.checkOnType) validate(e.document, true);
});
documents.onDidSave((e) => {
  if (cfg.checkOnSave) validate(e.document, false);
});
documents.onDidClose((e) => {
  const t = debounceTimers.get(e.document.uri);
  if (t) clearTimeout(t);
  debounceTimers.delete(e.document.uri);
  runningProcs.get(e.document.uri)?.abort();
  runningProcs.delete(e.document.uri);
  void connection.sendDiagnostics({ uri: e.document.uri, diagnostics: [] });
  lastPublished.delete(e.document.uri);
});

// ---- diagnostics (real compiler) -----------------------------------------

function toLspRange(line1: number, col1: number, text: string): Range {
  const line = Math.max(0, line1 - 1);
  const col = Math.max(0, col1 - 1);
  const lines = text.split('\n');
  const len = lines[line] !== undefined ? lines[line].length : 0;
  const startCol = Math.min(col, len);
  const endCol = Math.min(col + 1, Math.max(len, startCol + 1));
  return {
    start: { line, character: startCol },
    end: { line, character: endCol },
  };
}

function lexDiagnostics(doc: TextDocument): Diagnostic[] {
  const a = analyze(doc.uri, doc.getText());
  return a.lexDiagnostics.map((d) => ({
    range: {
      start: { line: d.line, character: d.col },
      end: { line: d.line, character: d.col + Math.max(1, d.end - d.start) },
    },
    severity: DiagnosticSeverity.Error,
    message: d.message,
    source: 'pooria',
  }));
}

function validate(doc: TextDocument, debounce: boolean): void {
  const uri = doc.uri;
  const existing = debounceTimers.get(uri);
  if (existing) clearTimeout(existing);
  if (debounce) {
    debounceTimers.set(uri, setTimeout(() => {
      debounceTimers.delete(uri);
      void runCompilerCheck(doc);
    }, cfg.debounceMs));
  } else {
    void runCompilerCheck(doc);
  }
}

async function runCompilerCheck(doc: TextDocument): Promise<void> {
  const uri = doc.uri;

  if (!compiler) await refreshCompiler();

  // always publish lexer diagnostics first (immediate feedback; replaced by
  // compiler output below when the compiler runs)
  if (!compiler) {
    publish(uri, lexDiagnostics(doc));
    return;
  }

  const fsPath = uriToPath(uri);
  if (!fsPath) {
    publish(uri, lexDiagnostics(doc));
    return;
  }

  // same-directory temp file so relative imports resolve correctly
  const dir = path.dirname(fsPath);
  const base = path.basename(fsPath).replace(/\.pooria$/, '');
  const tmp = path.join(dir, `.pooria-check-${process.pid}-${Math.random().toString(36).slice(2, 8)}.pooria`);
  try {
    fs.writeFileSync(tmp, doc.getText(), 'utf8');
  } catch (err) {
    connection.console.warn(`pooria: cannot write temp file: ${String(err)}`);
    publish(uri, lexDiagnostics(doc));
    return;
  }
  tempFiles.add(tmp);

  // cancel any in-flight check for this document
  runningProcs.get(uri)?.abort();
  const ac = new AbortController();
  runningProcs.set(uri, ac);

  const res = await runProcess(compiler!.path, ['check', tmp], {
    cwd: dir,
    timeoutMs: cfg.timeoutMs,
    signal: ac.signal,
  });

  runningProcs.delete(uri);
  try { fs.unlinkSync(tmp); } catch { /* already gone */ }
  tempFiles.delete(tmp);

  if (ac.signal.aborted) return; // superseded by a newer check

  if (res.timedOut) {
    connection.console.warn(`pooria: check timed out for ${base}`);
    publish(uri, lexDiagnostics(doc));
    return;
  }
  if (res.error && res.code === null) {
    connection.console.error(`pooria: check failed: ${res.error}`);
    compiler = null; // force re-discovery next time
    publish(uri, lexDiagnostics(doc));
    return;
  }

  const diags = parseDiagnostics(res.stderr);
  if (diags.length === 0 && res.code !== 0) {
    const cliErr = parseCliError(res.stderr);
    const d: Diagnostic = {
      range: Range.create(0, 0, 0, 1),
      severity: DiagnosticSeverity.Error,
      message: cliErr ?? `por check failed (exit ${res.code})`,
      source: 'pooria',
    };
    publish(uri, [d]);
    return;
  }

  // group by file: temp path maps back to the document's real path
  const byFile = new Map<string, Diagnostic[]>();
  const docText = doc.getText();
  for (const d of diags) {
    let file = d.file;
    if (file === tmp || path.resolve(file) === path.resolve(tmp)) {
      file = fsPath;
    } else if (!path.isAbsolute(file)) {
      file = path.resolve(dir, file);
    }
    const targetUri = pathToUri(file);
    let text = docText;
    if (targetUri !== uri) {
      try { text = fs.readFileSync(file, 'utf8'); } catch { text = ''; }
    }
    const diag: Diagnostic = {
      range: toLspRange(d.line, d.col, text),
      severity: d.severity === 'warning' ? DiagnosticSeverity.Warning : DiagnosticSeverity.Error,
      message: d.message,
      source: 'por',
    };
    const arr = byFile.get(targetUri) ?? [];
    arr.push(diag);
    byFile.set(targetUri, arr);
  }

  // publish for every affected file; clear stale ones
  const touched = new Set<string>([uri, ...byFile.keys()]);
  for (const u of touched) {
    publish(u, byFile.get(u) ?? []);
  }
}

function publish(uri: string, diagnostics: Diagnostic[]): void {
  const keys = new Set(diagnostics.map((d) => `${d.range.start.line}:${d.range.start.character}:${d.message}`));
  const prev = lastPublished.get(uri);
  if (prev && prev.size === 0 && keys.size === 0) return; // no change
  lastPublished.set(uri, keys);
  void connection.sendDiagnostics({ uri, diagnostics });
}

// ---- analysis helpers -----------------------------------------------------

function analysisOf(uri: string): Analysis | null {
  const entry = index.get(uri);
  if (entry) return entry.analysis;
  const doc = documents.get(uri);
  if (doc) {
    index.update(uri, uriToPath(uri), doc.getText());
    return index.get(uri)?.analysis ?? null;
  }
  return null;
}

function offsetAt(doc: TextDocument, pos: Position): number {
  return doc.offsetAt(pos);
}

/** Find the occurrence covering an offset (word-level). */
function occurrenceAt(a: Analysis, offset: number): Occurrence | null {
  for (const o of a.occurrences) {
    if (offset >= o.start && offset <= o.end) return o;
  }
  return null;
}

function targetKey(a: Analysis, target: ResolvedTarget): string | null {
  switch (target.type) {
    case 'symbol': return `sym:${target.uri}#${target.sym.nameStart}`;
    case 'prelude': return `prelude:${target.name}`;
    case 'builtinType': return `type:${target.name}`;
    case 'stdlib': return `std:${target.module}:${target.sym.name}`;
    case 'recordField':
      return `field:${target.uri}#${target.record.nameStart}:${target.field.name}`;
    default: return null;
  }
}

function resolveOccurrence(a: Analysis, occ: Occurrence): ResolvedTarget | null {
  if (occ.resolved.kind === 'prelude') return { type: 'prelude', name: occ.resolved.name };
  if (occ.resolved.kind === 'typeRef') {
    if (BUILTIN_TYPES.has(occ.resolved.name)) return { type: 'builtinType', name: occ.resolved.name };
    return index.resolve(a, occ);
  }
  return index.resolve(a, occ);
}

// ---- completion -----------------------------------------------------------

connection.onCompletion((params: CompletionParams): CompletionItem[] => {
  const doc = documents.get(params.textDocument.uri);
  if (!doc) return [];
  const a = analysisOf(doc.uri);
  if (!a) return [];
  const offset = offsetAt(doc, params.position);
  const text = doc.getText();
  const before = text.slice(0, offset);

  // after `use ` → module names
  if (/\buse\s+[\w"]*$/.test(before)) {
    const items: CompletionItem[] = [];
    for (const m of STDLIB) {
      items.push({
        label: m.name,
        kind: CompletionItemKind.Module,
        detail: 'POORIA standard library module',
        documentation: moduleDoc(m.name),
        insertText: m.name,
      });
    }
    for (const f of index.all()) {
      const base = path.basename(f.fsPath, '.pooria');
      if (base === 'main') continue;
      items.push({
        label: `"${base}"`,
        kind: CompletionItemKind.Module,
        detail: `workspace module (${path.basename(f.fsPath)})`,
        insertText: `"${base}"`,
      });
    }
    return items;
  }

  // after `Qualifier.` → module members
  const memberMatch = before.match(/([A-Za-z_][A-Za-z0-9_]*)\.\s*[\w]*$/);
  if (memberMatch && !/\buse\s+$/.test(before)) {
    const qualifier = memberMatch[1];
    const prefixMatch = before.match(/([A-Za-z_][A-Za-z0-9_]*)\.(?:[\w]*)$/);
    const prefix = prefixMatch
      ? before.slice(before.lastIndexOf('.') + 1).match(/[\w]*$/)?.[0] ?? ''
      : '';
    const imp = a.imports.find((i) => i.name === qualifier);
    if (imp) {
      const target = index.resolveImport(imp, a.uri, uriToPath(a.uri));
      const out: CompletionItem[] = [];
      if (target?.kind === 'stdlib') {
        for (const s of target.module.symbols) {
          if (prefix && !s.name.startsWith(prefix)) continue;
          out.push(stdlibCompletion(s, target.module.name));
        }
      } else if (target?.kind === 'file') {
        for (const s of target.entry.analysis.symbols) {
          if (prefix && !s.name.startsWith(prefix)) continue;
          out.push({
            label: s.name,
            kind: symbolCompletionKind(s.kind),
            detail: s.detail,
            documentation: s.doc ? { kind: 'markdown', value: s.doc } : undefined,
          });
        }
      }
      return out;
    }
  }

  // after `as ` → type names
  if (/\bas\s+[\w]*$/.test(before)) {
    const items: CompletionItem[] = [];
    for (const t of BUILTIN_TYPES) {
      items.push({
        label: t,
        kind: CompletionItemKind.TypeParameter,
        detail: BUILTIN_TYPE_DOCS[t],
      });
    }
    for (const s of a.symbols.filter((x) => x.kind === 'record')) {
      items.push({ label: s.name, kind: CompletionItemKind.Struct, detail: s.detail });
    }
    return items;
  }

  // default: keywords + visible symbols + prelude + builtin types
  const items: CompletionItem[] = [];
  const word = before.match(/[A-Za-z_][A-Za-z0-9_]*$/)?.[0] ?? '';
  for (const k of KEYWORDS) {
    if (word && !k.startsWith(word)) continue;
    items.push({ label: k, kind: CompletionItemKind.Keyword, sortText: '3' + k });
  }
  for (const p of PRELUDE_ENTRIES) {
    if (word && !p.name.startsWith(word)) continue;
    items.push({
      label: p.name,
      kind: CompletionItemKind.Function,
      detail: p.signature,
      documentation: { kind: 'markdown', value: p.doc },
      sortText: '1' + p.name,
    });
  }
  for (const t of BUILTIN_TYPES) {
    if (word && !t.startsWith(word)) continue;
    items.push({
      label: t, kind: CompletionItemKind.TypeParameter,
      detail: BUILTIN_TYPE_DOCS[t], sortText: '2' + t,
    });
  }
  for (const s of visibleSymbols(a, offset)) {
    if (word && !s.name.startsWith(word)) continue;
    items.push({
      label: s.name,
      kind: symbolCompletionKind(s.kind),
      detail: s.detail,
      documentation: s.doc ? { kind: 'markdown', value: s.doc } : undefined,
      sortText: '0' + s.name,
    });
  }
  // imported record types are usable bare (`Point { ... }`); functions and
  // variables must be qualified (`helpers.triple`) and are only offered
  // after the `Qualifier.` prefix above.
  {
    const seen = new Set(items.map((i) => i.label));
    for (const imp of a.imports) {
      const target = index.resolveImport(imp, a.uri, uriToPath(a.uri));
      const syms = target?.kind === 'file'
        ? target.entry.analysis.symbols
        : target?.kind === 'stdlib' ? target.module.symbols : [];
      for (const sym of syms) {
        if (sym.kind !== 'record' || seen.has(sym.name)) continue;
        if (word && !sym.name.startsWith(word)) continue;
        seen.add(sym.name);
        items.push({
          label: sym.name,
          kind: CompletionItemKind.Struct,
          detail: `${imp.name} — ${sym.detail}`,
          documentation: sym.doc ? { kind: 'markdown', value: sym.doc } : undefined,
          sortText: '0' + sym.name,
        });
      }
    }
  }
  return items;
});

function symbolCompletionKind(kind: string): CompletionItemKind {
  switch (kind) {
    case 'function':
    case 'native': return CompletionItemKind.Function;
    case 'record': return CompletionItemKind.Struct;
    case 'field': return CompletionItemKind.Field;
    case 'module': return CompletionItemKind.Module;
    case 'parameter': return CompletionItemKind.Variable;
    default: return CompletionItemKind.Variable;
  }
}

function stdlibCompletion(s: { name: string; kind: string; detail: string; doc?: string }, mod: string): CompletionItem {
  return {
    label: s.name,
    kind: symbolCompletionKind(s.kind),
    detail: `${mod}: ${s.detail}`,
    documentation: s.doc ? { kind: 'markdown', value: s.doc } : undefined,
  };
}

function moduleDoc(name: string): MarkupContent {
  const m = stdlibModule(name);
  if (!m) return { kind: 'plaintext', value: `module ${name}` };
  const list = m.symbols.map((s) => `- \`${s.detail}\``).join('\n');
  return { kind: 'markdown', value: `Standard library module **${name}**\n\n${list}` };
}

// ---- hover ----------------------------------------------------------------

connection.onHover((params): Hover | null => {
  const doc = documents.get(params.textDocument.uri);
  if (!doc) return null;
  const a = analysisOf(doc.uri);
  if (!a) return null;
  const offset = offsetAt(doc, params.position);
  const occ = occurrenceAt(a, offset);
  if (!occ) return null;
  const target = resolveOccurrence(a, occ);
  if (!target) return null;

  let md: string;
  switch (target.type) {
    case 'symbol':
      md = codeBlock(target.sym.detail) + (target.sym.doc ? `\n\n---\n\n${target.sym.doc}` : '');
      break;
    case 'prelude': {
      const p = preludeEntry(target.name)!;
      md = codeBlock(p.signature) + `\n\n---\n\n${p.doc}\n\n*POORIA prelude (always in scope).*`;
      break;
    }
    case 'builtinType':
      md = codeBlock(target.name) + `\n\n${BUILTIN_TYPE_DOCS[target.name]}`;
      break;
    case 'stdlib':
      md = codeBlock(target.sym.detail) +
        (target.sym.doc ? `\n\n---\n\n${target.sym.doc}` : '') +
        `\n\n*Standard library: ${target.module}.*`;
      break;
    case 'recordField':
      md = codeBlock(`${target.record.name}.${target.field.name} as ${target.field.type}`);
      break;
    default:
      return null;
  }
  return {
    contents: { kind: 'markdown', value: md },
    range: Range.create(occ.line, occ.col, occ.line, occ.col + occ.name.length),
  } satisfies Hover;
});

function codeBlock(s: string): string {
  return '```pooria\n' + s + '\n```';
}

// ---- definition -----------------------------------------------------------

connection.onDefinition((params: DefinitionParams): Location | null => {
  const doc = documents.get(params.textDocument.uri);
  if (!doc) return null;
  const a = analysisOf(doc.uri);
  if (!a) return null;
  const offset = offsetAt(doc, params.position);
  const occ = occurrenceAt(a, offset);
  if (!occ) return null;
  const target = resolveOccurrence(a, occ);
  if (!target) return null;

  switch (target.type) {
    case 'symbol':
      return Location.create(target.uri, Range.create(
        target.sym.line, target.sym.col,
        target.sym.line, target.sym.col + target.sym.name.length));
    case 'recordField':
      return Location.create(target.uri, Range.create(
        target.field.line, target.field.col,
        target.field.line, target.field.col + target.field.name.length));
    case 'stdlib': {
      // jump into the bundled library source shipped with the extension
      const m = stdlibModule(target.module);
      if (m?.bundled) {
        const libPath = path.join(__dirname, '..', '..', m.bundled);
        if (fs.existsSync(libPath)) {
          return Location.create(pathToUri(libPath), Range.create(
            0, 0, 0, 0));
        }
      }
      return null;
    }
    default:
      return null; // prelude / builtin types: no source location
  }
});

// ---- references -----------------------------------------------------------

function allReferences(a: Analysis, target: ResolvedTarget): { uri: string; occ: Occurrence }[] {
  const key = targetKey(a, target);
  if (!key) return [];
  const out: { uri: string; occ: Occurrence }[] = [];
  for (const f of index.all()) {
    for (const occ of f.analysis.occurrences) {
      const t = resolveOccurrence(f.analysis, occ);
      if (t && targetKey(f.analysis, t) === key) out.push({ uri: f.uri, occ });
    }
  }
  return out;
}

connection.onReferences((params: ReferenceParams): Location[] => {
  const doc = documents.get(params.textDocument.uri);
  if (!doc) return [];
  const a = analysisOf(doc.uri);
  if (!a) return [];
  const offset = offsetAt(doc, params.position);
  const occ = occurrenceAt(a, offset);
  if (!occ) return [];
  const target = resolveOccurrence(a, occ);
  if (!target) return [];
  return allReferences(a, target).map((r) =>
    Location.create(r.uri, Range.create(
      r.occ.line, r.occ.col, r.occ.line, r.occ.col + r.occ.name.length)));
});

// ---- rename ---------------------------------------------------------------

connection.onRenameRequest((params: RenameParams): WorkspaceEdit | null => {
  const doc = documents.get(params.textDocument.uri);
  if (!doc) return null;
  const a = analysisOf(doc.uri);
  if (!a) return null;
  const offset = offsetAt(doc, params.position);
  const occ = occurrenceAt(a, offset);
  if (!occ) return null;
  const target = resolveOccurrence(a, occ);
  if (!target) return null;
  // only user-declared symbols are renameable
  if (target.type !== 'symbol' && target.type !== 'recordField') return null;

  const refs = allReferences(a, target);
  const changes: Record<string, { range: Range; newText: string }[]> = {};
  for (const r of refs) {
    const arr = changes[r.uri] ?? [];
    arr.push({
      range: Range.create(r.occ.line, r.occ.col, r.occ.line, r.occ.col + r.occ.name.length),
      newText: params.newName,
    });
    changes[r.uri] = arr;
  }
  return { changes };
});

// ---- document symbols -----------------------------------------------------

connection.onDocumentSymbol((params): DocumentSymbol[] => {
  const a = analysisOf(params.textDocument.uri);
  if (!a) return [];
  return a.symbols.map((s) => {
    const sym: DocumentSymbol = {
      name: s.name,
      detail: s.detail,
      kind: symbolSymbolKind(s.kind),
      range: Range.create(s.line, s.col, s.line, s.col + s.name.length),
      selectionRange: Range.create(s.line, s.col, s.line, s.col + s.name.length),
    };
    if (s.kind === 'record' && s.fields?.length) {
      sym.children = s.fields.map((f) => ({
        name: f.name,
        detail: `as ${f.type}`,
        kind: SymbolKind.Field,
        range: Range.create(f.line, f.col, f.line, f.col + f.name.length),
        selectionRange: Range.create(f.line, f.col, f.line, f.col + f.name.length),
      }));
    }
    return sym;
  });
});

function symbolSymbolKind(kind: string): SymbolKind {
  switch (kind) {
    case 'function': return SymbolKind.Function;
    case 'native': return SymbolKind.Function;
    case 'record': return SymbolKind.Struct;
    case 'module': return SymbolKind.Module;
    case 'field': return SymbolKind.Field;
    default: return SymbolKind.Variable;
  }
}

// ---- workspace symbols ----------------------------------------------------

connection.onWorkspaceSymbol((params: WorkspaceSymbolParams): SymbolInformation[] => {
  const q = params.query.toLowerCase();
  const out: SymbolInformation[] = [];
  for (const f of index.all()) {
    for (const s of f.analysis.symbols) {
      if (!q || s.name.toLowerCase().includes(q)) {
        out.push({
          name: s.name,
          kind: symbolSymbolKind(s.kind),
          location: Location.create(f.uri, Range.create(
            s.line, s.col, s.line, s.col + s.name.length)),
        });
      }
      if (out.length >= 500) return out;
    }
  }
  return out;
});

// ---- signature help -------------------------------------------------------

connection.onSignatureHelp((params: SignatureHelpParams): SignatureHelp | null => {
  const doc = documents.get(params.textDocument.uri);
  if (!doc) return null;
  const a = analysisOf(doc.uri);
  if (!a) return null;
  const offset = offsetAt(doc, params.position);

  // innermost call containing the cursor
  let call = null as Analysis['calls'][number] | null;
  for (const c of a.calls) {
    if (offset >= c.openParen && offset <= c.closeParen) {
      if (!call || c.openParen > call.openParen) call = c;
    }
  }
  if (!call) return null;

  let detail: string | undefined;
  let paramsList: { name: string; type: string }[] | undefined;
  let docText: string | undefined;

  if (call.calleeModule) {
    const imp = a.imports.find((i) => i.name === call.calleeModule);
    if (imp) {
      const target = index.resolveImport(imp, a.uri, uriToPath(a.uri));
      const sym = target?.kind === 'stdlib'
        ? target.module.symbols.find((s) => s.name === call.calleeName)
        : target?.kind === 'file'
          ? target.entry.analysis.symbols.find((s) => s.name === call.calleeName)
          : undefined;
      if (sym) {
        detail = sym.detail;
        paramsList = sym.params;
        docText = sym.doc;
      }
    }
  } else {
    const visible = visibleSymbols(a, call.openParen);
    const sym = visible.find((s) =>
      s.name === call.calleeName && (s.kind === 'function' || s.kind === 'native'));
    if (sym) {
      detail = sym.detail;
      paramsList = sym.params;
      docText = sym.doc;
    } else {
      const p = preludeEntry(call.calleeName);
      if (p) {
        detail = p.signature;
        docText = p.doc;
        paramsList = parsePreludeParams(p.signature);
      }
    }
  }
  if (!detail) return null;

  let active = 0;
  for (const m of call.argMarkers) {
    if (offset > m) active++;
  }
  if (paramsList) active = Math.min(active, Math.max(0, paramsList.length - 1));
  else active = 0;

  const sig: SignatureInformation = {
    label: detail,
    parameters: (paramsList ?? []).map((p) => ({ label: `${p.name} as ${p.type}` })),
    documentation: docText ? { kind: 'markdown', value: docText } : undefined,
  };
  return { signatures: [sig], activeSignature: 0, activeParameter: active };
});

function parsePreludeParams(sig: string): { name: string; type: string }[] {
  const inner = sig.slice(sig.indexOf('(') + 1, sig.indexOf(')'));
  if (!inner.trim()) return [];
  return inner.split(',').map((p) => {
    const [name, ...rest] = p.trim().split(/\s+/);
    return { name, type: rest.join(' ') };
  });
}

// ---- document highlights --------------------------------------------------

connection.onDocumentHighlight((params: DocumentHighlightParams): DocumentHighlight[] => {
  const doc = documents.get(params.textDocument.uri);
  if (!doc) return [];
  const a = analysisOf(doc.uri);
  if (!a) return [];
  const offset = offsetAt(doc, params.position);
  const occ = occurrenceAt(a, offset);
  if (!occ) return [];
  const target = resolveOccurrence(a, occ);
  if (!target) return [];
  const key = targetKey(a, target);
  if (!key) return [];
  const out: DocumentHighlight[] = [];
  for (const o of a.occurrences) {
    const t = resolveOccurrence(a, o);
    if (t && targetKey(a, t) === key) {
      out.push({
        range: Range.create(o.line, o.col, o.line, o.col + o.name.length),
        kind: DocumentHighlightKind.Text,
      });
    }
  }
  return out;
});

// ---- code actions ---------------------------------------------------------

connection.onCodeAction((params: CodeActionParams): CodeAction[] => {
  const doc = documents.get(params.textDocument.uri);
  if (!doc) return [];
  const a = analysisOf(doc.uri);
  if (!a) return [];
  const out: CodeAction[] = [];

  for (const d of params.context.diagnostics) {
    const msg = d.message;

    // undefined name → add a `use` if some stdlib/workspace module provides it
    const undef = msg.match(/^undefined name '(\w+)'$/);
    if (undef) {
      const name = undef[1];
      const stdlibModules = [...new Set(findStdlibMembers(name).map((h) => h.module))];
      // a missing stdlib module import: `Math.sqrt` without `use Math.`
      if (STDLIB.some((m) => m.name === name) && !stdlibModules.length) {
        out.push({
          title: `Add 'use ${name}.'`,
          kind: 'quickfix',
          diagnostics: [d],
          edit: {
            changes: {
              [doc.uri]: [TextEdit.insert(importInsertPosition(a), `use ${name}.\n`)],
            },
          },
        });
      }
      for (const module of stdlibModules) {
        const edits: TextEdit[] = [
          TextEdit.insert(importInsertPosition(a), `use ${module}.\n`),
        ];
        // spec §8: members are reachable as `Name.member` — qualify a bare
        // call so the result actually compiles
        const occ = a.occurrences.find(
          (o) => o.name === name && o.line === d.range.start.line);
        if (occ) {
          edits.push(TextEdit.replace(
            Range.create(occ.line, occ.col, occ.line, occ.col + occ.name.length),
            `${module}.${name}`));
        }
        out.push({
          title: `Add 'use ${module}.' and qualify as ${module}.${name}`,
          kind: 'quickfix',
          diagnostics: [d],
          isPreferred: true,
          edit: { changes: { [doc.uri]: edits } },
        });
      }
      // a module qualifier used without `use` (`helpers.triple` with no import)
      for (const f of index.all()) {
        if (f.uri === doc.uri) continue;
        if (path.basename(f.fsPath, '.pooria') === name) {
          const rel = importPathBetween(uriToPath(doc.uri), f.fsPath);
          out.push({
            title: `Add 'use "${rel}".'`,
            kind: 'quickfix',
            diagnostics: [d],
            edit: {
              changes: {
                [doc.uri]: [TextEdit.insert(importInsertPosition(a), `use "${rel}".\n`)],
              },
            },
          });
        }
      }
      // workspace modules exporting the name
      for (const f of index.all()) {
        if (f.uri === doc.uri) continue;
        if (f.analysis.symbols.some((s) => s.name === name &&
            (s.kind === 'function' || s.kind === 'native' || s.kind === 'record' ||
             s.kind === 'variable'))) {
          const rel = importPathBetween(uriToPath(doc.uri), f.fsPath);
          const modName = path.basename(f.fsPath, '.pooria');
          const edits: TextEdit[] = [
            TextEdit.insert(importInsertPosition(a), `use "${rel}".\n`),
          ];
          const occ = a.occurrences.find(
            (o) => o.name === name && o.line === d.range.start.line);
          if (occ) {
            edits.push(TextEdit.replace(
              Range.create(occ.line, occ.col, occ.line, occ.col + occ.name.length),
              `${modName}.${name}`));
          }
          out.push({
            title: `Add 'use "${rel}".' and qualify as ${modName}.${name}`,
            kind: 'quickfix',
            diagnostics: [d],
            edit: { changes: { [doc.uri]: edits } },
          });
        }
      }
    }

    // unknown module → closest name
    const unk = msg.match(/^unknown module '([^']+)'/);
    if (unk) {
      const name = unk[1];
      const candidates = [
        ...STDLIB.map((m) => m.name),
        ...index.all().map((f) => path.basename(f.fsPath, '.pooria')),
        ...a.imports.map((i) => i.name),
      ];
      const best = candidates
        .map((c) => ({ c, d: editDistance(name.toLowerCase(), c.toLowerCase()) }))
        .filter((x) => x.d > 0 && x.d <= 2)
        .sort((x, y) => x.d - y.d)[0];
      if (best) {
        const imp = a.imports.find((i) => i.name === name ||
          (i.path && i.path.includes(name)));
        if (imp) {
          out.push({
            title: `Did you mean '${best.c}'?`,
            kind: 'quickfix',
            diagnostics: [d],
            edit: {
              changes: {
                [doc.uri]: [{
                  range: Range.create(imp.line, imp.col, imp.line, imp.col + name.length),
                  newText: best.c,
                }],
              },
            },
          });
        }
      }
    }
  }
  return out;
});

function importInsertPosition(a: Analysis): Position {
  if (a.imports.length) {
    const last = a.imports.reduce((m, i) => Math.max(m, i.line), 0);
    return Position.create(last + 1, 0);
  }
  return Position.create(0, 0);
}

function importPathBetween(fromFile: string, toFile: string): string {
  let rel = path.relative(path.dirname(fromFile), toFile).replace(/\\/g, '/');
  if (rel.endsWith('.pooria')) rel = rel.slice(0, -'.pooria'.length);
  else if (rel.endsWith('.por')) rel = rel.slice(0, -'.por'.length);
  return rel;
}

// ---- formatting -----------------------------------------------------------

connection.onDocumentFormatting((params: DocumentFormattingParams): TextEdit[] => {
  if (!cfg.formatEnabled) return [];
  const doc = documents.get(params.textDocument.uri);
  if (!doc) return [];
  const formatted = formatPoria(doc.getText(), { indentSize: cfg.indentSize });
  if (formatted === doc.getText()) return [];
  const end = doc.positionAt(doc.getText().length);
  return [{ range: Range.create(Position.create(0, 0), end), newText: formatted }];
});

// ---- semantic tokens ------------------------------------------------------

connection.languages.semanticTokens.on((params): SemanticTokens => {
  const a = analysisOf(params.textDocument.uri);
  if (!a) return { data: [] };
  return { data: semanticTokensFull(a, index) };
});

// ---- lifecycle ------------------------------------------------------------

process.on('exit', () => {
  for (const t of tempFiles) {
    try { fs.unlinkSync(t); } catch { /* ignore */ }
  }
});

documents.listen(connection);
connection.listen();
