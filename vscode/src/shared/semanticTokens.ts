/**
 * Semantic token classification from an Analysis (+ workspace resolution).
 * Returned as flat [deltaLine, deltaStartChar, length, tokenType, ...].
 */

import { Analysis, Occurrence, BUILTIN_TYPES } from './analyzer';
import { WorkspaceIndex } from './workspaceIndex';

/** Legend order — must match the server's SemanticTokensLegend. */
export const SEMANTIC_TOKEN_TYPES = [
  'namespace', // module
  'type',      // builtin + record types
  'function',  // functions, natives, prelude
  'parameter',
  'variable',
  'property',  // record fields
  'keyword',
  'string',
  'number',
  'comment',
] as const;

type TokType = (typeof SEMANTIC_TOKEN_TYPES)[number];

function typeIndex(t: TokType): number {
  return SEMANTIC_TOKEN_TYPES.indexOf(t);
}

/** Map of absolute offset → semantic token type (from resolutions). */
function occurrenceTypes(a: Analysis, index: WorkspaceIndex): Map<number, TokType> {
  const map = new Map<number, TokType>();
  for (const occ of a.occurrences) {
    const t = classifyOccurrence(a, index, occ);
    if (t) map.set(occ.start, t);
  }
  return map;
}

function classifyOccurrence(
  a: Analysis, index: WorkspaceIndex, occ: Occurrence,
): TokType | null {
  const r = occ.resolved;
  switch (r.kind) {
    case 'prelude':
      return 'function';
    case 'module':
      return 'namespace';
    case 'typeRef':
      return 'type';
    case 'member': {
      const target = index.resolveMember(a, occ);
      if (target?.type === 'symbol') return symKindToken(target.sym.kind);
      if (target?.type === 'stdlib') return symKindToken(target.sym.kind);
      return 'namespace'; // unresolved member after a known module
    }
    case 'symbol': {
      const all = [...a.symbols, ...a.scopes.flatMap((s) => s.symbols)];
      const sym = all.find(
        (s) => `${s.uri}#${s.nameStart}` === `${a.uri}#${r.declId.split('#')[1]}` ||
               `${s.uri}#${s.nameStart}` === r.declId);
      if (sym) return symKindToken(sym.kind);
      return 'variable';
    }
    case 'fieldLabel':
    case 'fieldAccess':
      return 'property';
    default:
      return null;
  }
}

function symKindToken(kind: string): TokType {
  switch (kind) {
    case 'function':
    case 'native':
      return 'function';
    case 'record':
      return 'type';
    case 'parameter':
      return 'parameter';
    case 'module':
      return 'namespace';
    case 'field':
      return 'property';
    default:
      return 'variable';
  }
}

/** Full semantic tokens for a document (LSP deltaLine encoding). */
export function semanticTokensFull(a: Analysis, index: WorkspaceIndex): number[] {
  const occMap = occurrenceTypes(a, index);
  const data: number[] = [];
  let prevLine = 0;
  let prevChar = 0;

  const push = (line: number, col: number, len: number, type: TokType): void => {
    if (len <= 0) return;
    data.push(line - prevLine, col - prevChar, len, typeIndex(type));
    prevLine = line;
    prevChar = col;
  };

  for (const t of a.tokens) {
    let type: TokType | null = occMap.get(t.start) ?? null;
    if (!type) {
      switch (t.kind) {
        case 'keyword':
          type = 'keyword';
          break;
        case 'comment':
          type = 'comment';
          break;
        case 'string':
          type = 'string';
          break;
        case 'int':
        case 'float':
          type = 'number';
          break;
        case 'ident':
          if (BUILTIN_TYPES.has(t.text)) type = 'type';
          break;
        default:
          break;
      }
    }
    if (type) push(t.line, t.col, t.end - t.start, type);
  }
  return data;
}
