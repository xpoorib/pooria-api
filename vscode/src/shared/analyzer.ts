/**
 * POORIA structural analyzer.
 *
 * A single-pass, token-based analysis of a POORIA source file that builds:
 *  - module-scope symbols (functions, natives, records, top-level lets)
 *  - block-scoped locals, parameters, loop variables, rescue bindings
 *  - imports
 *  - identifier occurrences with best-effort resolution
 *  - call sites (for signature help)
 *
 * This is EXTENSION-LOCAL structural analysis, not compiler verification:
 * diagnostics always come from the real `por` compiler. Member lookups
 * across modules are resolved separately through a WorkspaceIndex.
 */

import {
  Token, tokenize, BUILTIN_TYPES, PRELUDE,
} from './lexer';

export type SymKind =
  | 'function' | 'native' | 'record' | 'field'
  | 'variable' | 'parameter' | 'loopVariable' | 'module';

export interface ParamInfo {
  name: string;
  type: string;
  line: number;
  col: number;
  start: number;
  end: number;
}

export interface FieldInfo {
  name: string;
  type: string;
  line: number;
  col: number;
  start: number;
  end: number;
}

export interface SymbolInfo {
  name: string;
  kind: SymKind;
  /** uri of the declaring file */
  uri: string;
  line: number;
  col: number;
  /** offsets of the name token in the source */
  nameStart: number;
  nameEnd: number;
  /** e.g. "function fib(n as Int) as Int" */
  detail: string;
  /** contiguous `#` comment lines directly above the declaration */
  doc?: string;
  params?: ParamInfo[];
  ret?: string;
  fields?: FieldInfo[];
  /** for kind==='module': the import that introduced it */
  importIndex?: number;
  /** inferred record type of a variable, when known (annotation or literal) */
  valueType?: string;
}

export interface ImportInfo {
  /** binding name (`use Math.` → "Math", `use "helpers.pooria".` → "helpers") */
  name: string;
  /** literal path for file imports */
  path?: string;
  line: number;
  col: number;
  nameStart: number;
  nameEnd: number;
}

export type Resolution =
  | { kind: 'symbol'; declId: string }
  | { kind: 'prelude'; name: string }
  | { kind: 'module'; importIndex: number }
  /** qualified member: Mod.name — resolved via WorkspaceIndex */
  | { kind: 'member'; importIndex: number; member: string }
  /** record literal field label: Name { field: ... } */
  | { kind: 'fieldLabel'; recordName?: string; member: string }
  /** field access on a value: x.f */
  | { kind: 'fieldAccess'; receiver: string; member: string }
  | { kind: 'typeRef'; name: string }
  | { kind: 'unresolved' };

export interface Occurrence {
  name: string;
  start: number;
  end: number;
  line: number;
  col: number;
  resolved: Resolution;
}

export interface CallSite {
  calleeStart: number;
  calleeEnd: number;
  calleeName: string;
  /** module qualifier if the call is Mod.fn(...) */
  calleeModule?: string;
  /** offsets of '(' plus just after each top-level ',' */
  argMarkers: number[];
  openParen: number;
  closeParen: number;
}

export interface LexDiagnostic {
  message: string;
  line: number;
  col: number;
  start: number;
  end: number;
}

export interface Scope {
  id: number;
  parent: Scope | null;
  start: number;
  end: number;
  symbols: SymbolInfo[];
}

export interface Analysis {
  uri: string;
  text: string;
  tokens: Token[];
  symbols: SymbolInfo[];      // module scope only
  imports: ImportInfo[];
  occurrences: Occurrence[];
  calls: CallSite[];
  scopes: Scope[];
  lexDiagnostics: LexDiagnostic[];
}

export function declIdOf(uri: string, nameStart: number): string {
  return `${uri}#${nameStart}`;
}

/** Type-expression text from tokens [from, to). */
function typeText(tokens: Token[], from: number, to: number): string {
  return tokens.slice(from, to).map((t) => t.text).join('').replace(/\s+/g, '');
}

export class Analyzer {
  private tokens: Token[];
  private text: string;
  private uri: string;
  private i = 0;

  private scopeStack: Scope[] = [];
  private scopes: Scope[] = [];
  private symbols: SymbolInfo[] = [];
  private imports: ImportInfo[] = [];
  private occurrences: Occurrence[] = [];
  private calls: CallSite[] = [];
  private lexDiagnostics: LexDiagnostic[] = [];
  private symIndex = new Map<string, SymbolInfo>();

  private nextScopeId = 0;
  /** pending `for` variable, bound when its `do` arrives */
  private pendingForVar: { tok: Token } | null = null;
  /** record type whose literal labels we are seeing: Name { ... } */
  private pendingRecordLit: string | undefined;

  constructor(uri: string, text: string) {
    this.uri = uri;
    this.text = text;
    this.tokens = tokenize(text);
    for (const t of this.tokens) {
      if (t.kind === 'error') {
        this.lexDiagnostics.push({
          message: t.message ?? 'invalid token',
          line: t.line, col: t.col, start: t.start, end: t.end,
        });
      }
    }
  }

  run(): Analysis {
    this.pushScope(0);
    while (!this.eof()) {
      this.step();
      if (this.i >= this.tokens.length) break;
    }
    const end = this.text.length;
    for (let k = this.scopeStack.length - 1; k >= 0; k--) this.scopeStack[k].end = end;
    return {
      uri: this.uri,
      text: this.text,
      tokens: this.tokens,
      symbols: this.symbols,
      imports: this.imports,
      occurrences: this.occurrences,
      calls: this.calls,
      scopes: this.scopes,
      lexDiagnostics: this.lexDiagnostics,
    };
  }

  // ---- token helpers -----------------------------------------------------

  private at(off = 0): Token {
    const idx = Math.min(this.i + off, this.tokens.length - 1);
    return this.tokens[idx];
  }
  private eof(): boolean {
    return this.at().kind === 'eof';
  }
  private isKw(kw: string, off = 0): boolean {
    const t = this.at(off);
    return t.kind === 'keyword' && t.text === kw;
  }
  private isOp(op: string, off = 0): boolean {
    const t = this.at(off);
    return t.kind === 'op' && t.text === op;
  }
  private advance(): Token {
    const t = this.tokens[Math.min(this.i, this.tokens.length - 1)];
    if (this.i < this.tokens.length - 1) this.i++;
    return t;
  }

  // ---- scopes ------------------------------------------------------------

  private pushScope(start: number): Scope {
    const parent = this.scopeStack.length
      ? this.scopeStack[this.scopeStack.length - 1]
      : null;
    const s: Scope = { id: this.nextScopeId++, parent, start, end: -1, symbols: [] };
    this.scopes.push(s);
    this.scopeStack.push(s);
    return s;
  }
  private popScope(end: number): void {
    const s = this.scopeStack.pop();
    if (s) s.end = end;
  }
  private currentScope(): Scope {
    return this.scopeStack[this.scopeStack.length - 1];
  }

  private declare(sym: SymbolInfo): SymbolInfo {
    this.currentScope().symbols.push(sym);
    this.symIndex.set(declIdOf(sym.uri, sym.nameStart), sym);
    return sym;
  }

  /** Declare in the module (top-level) scope regardless of nesting. */
  private declareTop(sym: SymbolInfo): SymbolInfo {
    const mod = this.scopeStack[0];
    mod.symbols.push(sym);
    this.symbols.push(sym);
    this.symIndex.set(declIdOf(sym.uri, sym.nameStart), sym);
    return sym;
  }

  // ---- occurrence recording ---------------------------------------------

  private occur(tok: Token, resolved: Resolution): void {
    this.occurrences.push({
      name: tok.text,
      start: tok.start, end: tok.end,
      line: tok.line, col: tok.col,
      resolved,
    });
  }

  private resolveName(tok: Token): Resolution {
    const name = tok.text;
    for (let s = this.scopeStack.length - 1; s >= 0; s--) {
      const scope = this.scopeStack[s];
      for (let k = scope.symbols.length - 1; k >= 0; k--) {
        const hit = scope.symbols[k];
        if (hit.name === name) {
          if (hit.kind === 'module') {
            return { kind: 'module', importIndex: hit.importIndex ?? 0 };
          }
          return { kind: 'symbol', declId: declIdOf(this.uri, hit.nameStart) };
        }
      }
    }
    for (let k = 0; k < this.imports.length; k++) {
      if (this.imports[k].name === name) return { kind: 'module', importIndex: k };
    }
    if (PRELUDE.includes(name)) return { kind: 'prelude', name };
    return { kind: 'unresolved' };
  }

  // ---- doc comments ------------------------------------------------------

  private docAbove(declLine: number): string | undefined {
    const lines = this.text.split('\n');
    const docs: string[] = [];
    let l = declLine - 1;
    while (l >= 0) {
      const line = lines[l].trim();
      if (line.startsWith('#')) {
        docs.unshift(line.replace(/^#\s?/, ''));
        l--;
      } else {
        break;
      }
    }
    return docs.length ? docs.join('\n') : undefined;
  }

  // ---- main walk ---------------------------------------------------------

  private step(): void {
    const t = this.at();

    if (t.kind === 'comment' || t.kind === 'error') {
      this.advance();
      return;
    }

    if (t.kind === 'op') {
      if (t.text === '}') this.pendingRecordLit = undefined;
      this.advance();
      return;
    }

    if (t.kind === 'keyword') {
      switch (t.text) {
        case 'use': this.parseUse(); return;
        case 'type': this.parseTypeDecl(); return;
        case 'function': this.parseFunction(); return;
        case 'native': this.parseNative(); return;
        case 'let':
        case 'fix': this.parseLet(); return;
        case 'for': this.parseFor(); return;
        case 'attempt':
          this.advance();
          this.pushScope(t.start);
          return;
        case 'rescue': this.parseRescue(); return;
        case 'else':
          this.advance();
          // close the previous branch; a plain `else` opens a new branch
          // scope (an `else if` leaves the following `then` to do that)
          this.popScope(t.start);
          if (!this.isKw('if')) this.pushScope(t.start);
          return;
        case 'then':
        case 'do':
          this.advance();
          this.pushScope(t.start);
          if (this.pendingForVar) {
            const pv = this.pendingForVar;
            this.pendingForVar = null;
            const sym = this.symFrom(pv.tok, 'loopVariable', pv.tok.text, pv.tok.text);
            this.declare(sym);
          }
          return;
        case 'end':
          this.advance();
          this.pendingForVar = null;
          if (this.scopeStack.length > 1) this.popScope(t.start);
          return;
        default:
          break; // remaining keywords fall through to the generic walk
      }
    }

    if (t.kind === 'ident') {
      this.parseIdentExpr();
      return;
    }

    this.advance();
  }

  private symFrom(tok: Token, kind: SymKind, name: string, detail = ''): SymbolInfo {
    return {
      name, kind,
      uri: this.uri,
      line: tok.line, col: tok.col,
      nameStart: tok.start, nameEnd: tok.end,
      detail,
    };
  }

  private parseUse(): void {
    this.advance(); // use
    const t = this.at();
    if (t.kind === 'ident') {
      this.advance();
      const imp: ImportInfo = {
        name: t.text,
        line: t.line, col: t.col,
        nameStart: t.start, nameEnd: t.end,
      };
      this.imports.push(imp);
      this.occur(t, { kind: 'module', importIndex: this.imports.length - 1 });
      const sym = this.symFrom(t, 'module', t.text, `module ${t.text}`);
      sym.importIndex = this.imports.length - 1;
      this.declareTop(sym);
      if (this.isOp('.')) this.advance();
      return;
    }
    if (t.kind === 'string') {
      this.advance();
      const path = t.text.slice(1, -1);
      const base = path.split('/').pop() ?? path;
      const name = base.replace(/\.pooria$/, '');
      const imp: ImportInfo = {
        name, path,
        line: t.line, col: t.col,
        nameStart: t.start, nameEnd: t.end,
      };
      this.imports.push(imp);
      const sym = this.symFrom(t, 'module', name, `module ${name}`);
      sym.importIndex = this.imports.length - 1;
      this.declareTop(sym);
      if (this.isOp('.')) this.advance();
      return;
    }
    this.advance();
  }

  private parseTypeDecl(): void {
    const kw = this.advance(); // type
    const nameTok = this.at();
    if (nameTok.kind !== 'ident') return;
    this.advance();
    const sym = this.symFrom(nameTok, 'record', nameTok.text, `type ${nameTok.text}`);
    sym.doc = this.docAbove(kw.line);
    sym.fields = [];
    if (this.isOp('{')) {
      this.advance();
      while (!this.eof() && !this.isOp('}')) {
        const ft = this.at();
        if (ft.kind === 'ident') {
          this.advance();
          if (this.isKw('as')) this.advance(); // `x as Int` — type starts after `as`
          const typeStart = this.i;
          let typeEnd = this.i;
          while (!this.eof() && !this.isOp(',') && !this.isOp('}')) {
            this.advance();
            typeEnd = this.i;
          }
          const field: FieldInfo = {
            name: ft.text,
            type: typeText(this.tokens, typeStart, typeEnd),
            line: ft.line, col: ft.col,
            start: ft.start, end: ft.end,
          };
          sym.fields!.push(field);
          this.occurrences.push({
            name: ft.text, start: ft.start, end: ft.end,
            line: ft.line, col: ft.col,
            resolved: { kind: 'symbol', declId: declIdOf(this.uri, ft.start) },
          });
          this.markTypeRange(typeStart, typeEnd);
        } else {
          this.advance();
        }
        if (this.isOp(',')) this.advance();
      }
      if (this.isOp('}')) this.advance();
    }
    this.declareTop(sym);
  }

  /** mark IDENT tokens in [from,to) that are type references */
  private markTypeRange(from: number, to: number): void {
    for (let k = from; k < to && k < this.tokens.length; k++) {
      const t = this.tokens[k];
      if (t.kind !== 'ident') continue;
      if (BUILTIN_TYPES.has(t.text) || this.isRecordName(t.text)) {
        this.occurrences.push({
          name: t.text, start: t.start, end: t.end,
          line: t.line, col: t.col,
          resolved: { kind: 'typeRef', name: t.text },
        });
      }
    }
  }

  private isRecordName(name: string): boolean {
    return this.symbols.some((s) => s.kind === 'record' && s.name === name);
  }

  /**
   * Consume a type expression: `Int`, `List[Int]`, `Map[Text, Int]`.
   * Stops at separators outside brackets so param lists keep their commas.
   */
  private consumeType(): string {
    const start = this.i;
    if (this.eof()) return '';
    const first = this.at();
    if (first.kind !== 'ident') return '';
    let depth = 0;
    let consumed = 0;
    while (!this.eof()) {
      const t = this.at();
      if (t.kind === 'op' && t.text === '[') { depth++; this.advance(); consumed++; continue; }
      if (t.kind === 'op' && t.text === ']') {
        if (depth === 0) break;
        depth--; this.advance(); consumed++; continue;
      }
      if (t.kind === 'op' && t.text === ',') {
        if (depth === 0) break;
        this.advance(); consumed++; continue;
      }
      if (t.kind === 'ident') {
        if (depth > 0 || consumed === 0) { this.advance(); consumed++; continue; }
        break;
      }
      break;
    }
    this.markTypeRange(start, this.i);
    return typeText(this.tokens, start, this.i);
  }

  private parseParams(intoFunctionScope: boolean): ParamInfo[] {
    const params: ParamInfo[] = [];
    if (!this.isOp('(')) return params;
    this.advance();
    while (!this.eof() && !this.isOp(')')) {
      const nameTok = this.at();
      if (nameTok.kind === 'ident') {
        this.advance();
        let typeStr = '';
        if (this.isKw('as')) {
          this.advance();
          typeStr = this.consumeType();
        }
        const p: ParamInfo = {
          name: nameTok.text, type: typeStr,
          line: nameTok.line, col: nameTok.col,
          start: nameTok.start, end: nameTok.end,
        };
        params.push(p);
        if (intoFunctionScope) {
          const sym = this.symFrom(nameTok, 'parameter', nameTok.text, `${nameTok.text} as ${typeStr}`);
          this.declare(sym);
          this.occurrences.push({
            name: nameTok.text, start: nameTok.start, end: nameTok.end,
            line: nameTok.line, col: nameTok.col,
            resolved: { kind: 'symbol', declId: declIdOf(this.uri, nameTok.start) },
          });
        }
      } else {
        this.advance();
      }
      if (this.isOp(',')) this.advance();
    }
    if (this.isOp(')')) this.advance();
    return params;
  }

  private parseFunction(): void {
    const kw = this.advance(); // function
    let nameTok: Token | null = null;
    if (this.at().kind === 'ident' && !this.isOp('(')) {
      nameTok = this.advance();
    }
    // the function's scope opens BEFORE its parameters
    this.pushScope(kw.start);
    const params = this.parseParams(true);
    let ret = '';
    if (this.isKw('as')) {
      this.advance();
      ret = this.consumeType();
    }
    const detail = `function ${nameTok ? nameTok.text : '(anonymous)'}(${
      params.map((p) => `${p.name} as ${p.type}`).join(', ')})${ret ? ` as ${ret}` : ''}`;

    if (nameTok) {
      const sym = this.symFrom(nameTok, 'function', nameTok.text, detail);
      sym.params = params;
      sym.ret = ret;
      sym.doc = this.docAbove(kw.line);
      this.declareTop(sym);
      this.occurrences.push({
        name: nameTok.text, start: nameTok.start, end: nameTok.end,
        line: nameTok.line, col: nameTok.col,
        resolved: { kind: 'symbol', declId: declIdOf(this.uri, nameTok.start) },
      });
    }
    // body tokens are walked normally; `end` pops this scope
  }

  private parseNative(): void {
    const kw = this.advance(); // native
    const nameTok = this.at();
    if (nameTok.kind !== 'ident') return;
    this.advance();
    // native has no body: keep its parameters out of the module scope
    this.pushScope(kw.start);
    const params = this.parseParams(true);
    let ret = '';
    if (this.isKw('as')) {
      this.advance();
      ret = this.consumeType();
    }
    if (this.isOp('.')) this.advance();
    this.popScope(this.at().start);

    const detail = `native ${nameTok.text}(${
      params.map((p) => `${p.name} as ${p.type}`).join(', ')})${ret ? ` as ${ret}` : ''}`;
    const sym = this.symFrom(nameTok, 'native', nameTok.text, detail);
    sym.params = params;
    sym.ret = ret;
    sym.doc = this.docAbove(kw.line);
    this.declareTop(sym);
    this.occurrences.push({
      name: nameTok.text, start: nameTok.start, end: nameTok.end,
      line: nameTok.line, col: nameTok.col,
      resolved: { kind: 'symbol', declId: declIdOf(this.uri, nameTok.start) },
    });
  }

  private parseLet(): void {
    const kw = this.advance(); // let | fix
    const nameTok = this.at();
    if (nameTok.kind !== 'ident') return;
    this.advance();
    let typeStr = '';
    if (this.isKw('as')) {
      this.advance();
      typeStr = this.consumeType();
    }
    const detail = `${kw.text} ${nameTok.text}${typeStr ? ` as ${typeStr}` : ''}`;
    const sym = this.symFrom(nameTok, 'variable', nameTok.text, detail);
    sym.doc = this.docAbove(kw.line);
    if (typeStr) {
      sym.valueType = typeStr;
    } else if (this.isKw('be') && this.at(1).kind === 'ident' && this.isOp('{', 2)) {
      // `let p be Point { ... }`
      sym.valueType = this.at(1).text;
    }
    if (this.scopeStack.length === 1) this.declareTop(sym);
    else this.declare(sym);
    this.occurrences.push({
      name: nameTok.text, start: nameTok.start, end: nameTok.end,
      line: nameTok.line, col: nameTok.col,
      resolved: { kind: 'symbol', declId: declIdOf(this.uri, nameTok.start) },
    });
    if (this.isKw('be')) this.advance();
    // initializer tokens are walked generically by step()
  }

  private parseFor(): void {
    this.advance(); // for
    const varTok = this.at();
    if (varTok.kind === 'ident') {
      this.advance();
      this.pendingForVar = { tok: varTok };
      this.occur(varTok, { kind: 'symbol', declId: declIdOf(this.uri, varTok.start) });
    }
    // `in` / `from ... to ... [by ...]` tokens are walked generically;
    // the `do` binds the loop variable into a fresh scope
  }

  private parseRescue(): void {
    const kw = this.advance(); // rescue
    this.popScope(kw.start);
    this.pushScope(kw.start);
    if (this.at().kind === 'ident' &&
        this.at(1).kind === 'keyword' && this.at(1).text === 'as') {
      const nameTok = this.advance();
      this.advance(); // as
      const typeStr = this.consumeType();
      const sym = this.symFrom(nameTok, 'variable', nameTok.text, `${nameTok.text} as ${typeStr}`);
      this.declare(sym);
      this.occurrences.push({
        name: nameTok.text, start: nameTok.start, end: nameTok.end,
        line: nameTok.line, col: nameTok.col,
        resolved: { kind: 'symbol', declId: declIdOf(this.uri, nameTok.start) },
      });
    }
  }

  // ---- generic identifier / expression walk ------------------------------

  private parseIdentExpr(): void {
    const t = this.advance();

    // record-literal field label: `ident :`
    if (this.isOp(':')) {
      this.occur(t, {
        kind: 'fieldLabel',
        recordName: this.pendingRecordLit,
        member: t.text,
      });
      return;
    }

    const resolved = this.resolveName(t);

    // entering a record literal: `Point {`
    if (this.isOp('{')) {
      const sym = resolved.kind === 'symbol' ? this.symIndex.get(resolved.declId) : undefined;
      if (sym && sym.kind === 'record') this.pendingRecordLit = sym.name;
    }

    this.occur(t, resolved);

    // call?
    if (this.isOp('(')) {
      this.recordCall(t);
    }

    // member access chain: a.b.c
    let receiver = t.text;
    let chain: Resolution = resolved;
    while (this.isOp('.') && this.at(1).kind === 'ident') {
      this.advance(); // dot
      const mem = this.advance();
      if (chain.kind === 'module') {
        this.occur(mem, { kind: 'member', importIndex: chain.importIndex, member: mem.text });
      } else {
        this.occur(mem, { kind: 'fieldAccess', receiver, member: mem.text });
      }
      if (this.isOp('(')) this.recordCall(mem, receiver);
      receiver = mem.text;
      chain = { kind: 'unresolved' };
    }
  }

  private recordCall(callee: Token, moduleQualifier?: string): void {
    const open = this.advance(); // '('
    const argMarkers: number[] = [open.end];
    let depth = 1;
    while (!this.eof()) {
      const t = this.at();
      if (t.kind === 'op' && t.text === '(') depth++;
      if (t.kind === 'op' && t.text === ')') {
        depth--;
        if (depth === 0) { this.advance(); break; }
      }
      if (depth === 1 && t.kind === 'op' && t.text === ',') {
        this.advance();
        argMarkers.push(t.end);
        continue;
      }
      if (t.kind === 'ident') {
        this.parseIdentExpr();
        continue;
      }
      this.advance();
    }
    this.calls.push({
      calleeStart: callee.start,
      calleeEnd: callee.end,
      calleeName: callee.text,
      calleeModule: moduleQualifier,
      argMarkers,
      openParen: open.start,
      closeParen: this.tokens[Math.max(0, this.i - 1)].end,
    });
  }
}

/** Analyze a source text. */
export function analyze(uri: string, text: string): Analysis {
  return new Analyzer(uri, text).run();
}

/** Scope containing an offset (innermost), for completion. */
export function scopeAt(a: Analysis, offset: number): Scope | null {
  let best: Scope | null = null;
  for (const s of a.scopes) {
    if (s.start <= offset && (s.end < 0 || offset <= s.end)) {
      if (!best || s.start > best.start || (s.start === best.start && s.id > best.id)) {
        best = s;
      }
    }
  }
  return best;
}

/** All symbols visible from an offset (scope chain innermost → module). */
export function visibleSymbols(a: Analysis, offset: number): SymbolInfo[] {
  const out: SymbolInfo[] = [];
  let s = scopeAt(a, offset);
  const seen = new Set<string>();
  while (s) {
    for (const sym of s.symbols) {
      const id = declIdOf(sym.uri, sym.nameStart);
      if (!seen.has(id)) { seen.add(id); out.push(sym); }
    }
    s = s.parent;
  }
  return out;
}

export { BUILTIN_TYPES, PRELUDE };
