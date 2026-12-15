/**
 * POORIA lexer — a faithful TypeScript port of the reference lexer
 * (src/lexer.c) against spec/POORIA.md §2.
 *
 * Rules mirrored from the compiler:
 *  - comments: `#` to end of line (no block comments)
 *  - identifiers: (letter | "_") { letter | digit | "_" }
 *  - integers: decimal with `_` separators, or 0x hex
 *  - floats: fraction `.` only between digits; exponent only when a digit
 *    follows the optional sign (otherwise the `e` belongs to an identifier)
 *  - strings: double quoted, may span lines, escapes \n \t \r \\ \"
 *  - dual `.` rule: `5.5` is a float, `5.` is int + statement terminator
 */

export type TokenKind =
  | 'keyword'
  | 'ident'
  | 'int'
  | 'float'
  | 'string'
  | 'comment'
  | 'op'
  | 'error'
  | 'eof';

export interface Token {
  kind: TokenKind;
  /** Raw source text of the token (for strings: including quotes). */
  text: string;
  /** 0-based line. */
  line: number;
  /** 0-based UTF-16 column. */
  col: number;
  /** Absolute offsets into the source. */
  start: number;
  end: number;
  /** Diagnostic message when kind === 'error'. */
  message?: string;
}

export const KEYWORDS: ReadonlySet<string> = new Set([
  'use', 'type', 'function', 'native', 'as',
  'let', 'fix', 'be', 'set', 'to',
  'if', 'then', 'else', 'while', 'do',
  'for', 'in', 'from', 'by',
  'return', 'break', 'continue', 'raise',
  'attempt', 'rescue', 'end',
  'and', 'or', 'not',
  'true', 'false', 'nil',
]);

export const BUILTIN_TYPES: ReadonlySet<string> = new Set([
  'Int', 'Num', 'Bool', 'Text', 'Void', 'Nil', 'Any', 'Func', 'Error',
]);

/** Prelude of exactly eight names (spec §7.1). */
export const PRELUDE: readonly string[] = [
  'print', 'input', 'len', 'type_of', 'to_text', 'to_int', 'to_num', 'assert',
];

function isLetter(c: string): boolean {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
function isDigit(c: string): boolean {
  return c >= '0' && c <= '9';
}
function isHex(c: string): boolean {
  return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
function isIdentStart(c: string): boolean {
  return isLetter(c) || c === '_';
}
function isIdentPart(c: string): boolean {
  return isIdentStart(c) || isDigit(c);
}

const MULTI_OPS = ['==', '!=', '<=', '>='];
const SINGLE_OPS = new Set([
  '+', '-', '*', '/', '%', '<', '>', '(', ')', '[', ']', '{', '}', ',', ':', '.',
]);

export class Lexer {
  private src: string;
  private pos = 0;
  private line = 0;
  private lineStart = 0;

  constructor(source: string) {
    this.src = source;
  }

  /** Tokenize the entire source. */
  tokenize(): Token[] {
    const out: Token[] = [];
    for (;;) {
      const t = this.next();
      out.push(t);
      if (t.kind === 'eof') break;
    }
    return out;
  }

  private colAt(pos: number): number {
    return pos - this.lineStart;
  }

  private mk(kind: TokenKind, start: number, line: number, col: number, message?: string): Token {
    const t: Token = {
      kind,
      text: this.src.slice(start, this.pos),
      line,
      col,
      start,
      end: this.pos,
    };
    if (message !== undefined) t.message = message;
    return t;
  }

  private advanceLine(): void {
    // called when consuming a newline character
    this.line++;
    this.lineStart = this.pos; // pos already past the newline
  }

  next(): Token {
    // skip whitespace (tracking line numbers)
    while (this.pos < this.src.length) {
      const c = this.src[this.pos];
      if (c === '\n') {
        this.pos++;
        this.advanceLine();
      } else if (c === ' ' || c === '\t' || c === '\r') {
        this.pos++;
      } else {
        break;
      }
    }
    const start = this.pos;
    const line = this.line;
    const col = this.colAt(start);

    if (start >= this.src.length) {
      return this.mk('eof', start, line, col);
    }

    const c = this.src[this.pos];

    // comment
    if (c === '#') {
      while (this.pos < this.src.length && this.src[this.pos] !== '\n') this.pos++;
      return this.mk('comment', start, line, col);
    }

    // string (may span lines)
    if (c === '"') {
      this.pos++;
      let closed = false;
      let badEscape = false;
      while (this.pos < this.src.length) {
        const ch = this.src[this.pos];
        if (ch === '\\') {
          const e = this.pos + 1 < this.src.length ? this.src[this.pos + 1] : '';
          if (e === 'n' || e === 't' || e === 'r' || e === '\\' || e === '"') {
            this.pos += 2;
          } else if (e === '') {
            this.pos++;
          } else {
            badEscape = true;
            this.pos += 2;
            if (e === '\n') this.advanceLine();
          }
        } else if (ch === '\n') {
          this.pos++;
          this.advanceLine();
        } else if (ch === '"') {
          this.pos++;
          closed = true;
          break;
        } else {
          this.pos++;
        }
      }
      if (!closed) {
        return this.mk('error', start, line, col, 'unterminated string literal');
      }
      if (badEscape) {
        return this.mk('error', start, line, col, 'unknown escape sequence in string literal');
      }
      return this.mk('string', start, line, col);
    }

    // identifier / keyword
    if (isIdentStart(c)) {
      while (this.pos < this.src.length && isIdentPart(this.src[this.pos])) this.pos++;
      const text = this.src.slice(start, this.pos);
      return this.mk(KEYWORDS.has(text) ? 'keyword' : 'ident', start, line, col);
    }

    // number
    if (isDigit(c)) {
      return this.lexNumber(start, line, col);
    }

    // operators / punctuation
    const two = this.src.slice(this.pos, this.pos + 2);
    if (MULTI_OPS.includes(two)) {
      this.pos += 2;
      return this.mk('op', start, line, col);
    }
    if (c === '=' ) {
      this.pos++;
      return this.mk('error', start, line, col,
        "unexpected '='; POORIA has no '=' operator (use 'set x to ...' or '==')");
    }
    if (SINGLE_OPS.has(c)) {
      this.pos++;
      return this.mk('op', start, line, col);
    }

    // unknown character
    this.pos++;
    return this.mk('error', start, line, col, `unexpected character '${c}'`);
  }

  private lexNumber(start: number, line: number, col: number): Token {
    const src = this.src;
    let isFloat = false;

    if (src[this.pos] === '0' && (src[this.pos + 1] === 'x' || src[this.pos + 1] === 'X') &&
        this.pos + 2 < src.length && isHex(src[this.pos + 2])) {
      this.pos += 3;
      while (this.pos < src.length && (isHex(src[this.pos]) || src[this.pos] === '_')) this.pos++;
      // identifier characters may not trail a hex literal
      if (this.pos < src.length && isIdentPart(src[this.pos])) {
        while (this.pos < src.length && isIdentPart(src[this.pos])) this.pos++;
        return this.mk('error', start, line, col, 'malformed number literal');
      }
      return this.mk('int', start, line, col);
    }

    while (this.pos < src.length && (isDigit(src[this.pos]) || src[this.pos] === '_')) this.pos++;

    // fraction: '.' only when a digit follows (spec §2.6 dual-dot rule)
    if (src[this.pos] === '.' && isDigit(src[this.pos + 1] ?? '')) {
      isFloat = true;
      this.pos++;
      while (this.pos < src.length && (isDigit(src[this.pos]) || src[this.pos] === '_')) this.pos++;
    }

    // exponent (only when a digit follows the optional sign)
    if (src[this.pos] === 'e' || src[this.pos] === 'E') {
      let p = this.pos + 1;
      if (src[p] === '+' || src[p] === '-') p++;
      if (p < src.length && isDigit(src[p])) {
        isFloat = true;
        this.pos = p;
        while (this.pos < src.length && (isDigit(src[this.pos]) || src[this.pos] === '_')) this.pos++;
      }
      // else: not an exponent — leave pos so `e` starts an identifier
    }

    // trailing identifier chars make the literal malformed (e.g. 123abc)
    if (this.pos < src.length && isIdentPart(src[this.pos])) {
      while (this.pos < src.length && isIdentPart(src[this.pos])) this.pos++;
      return this.mk('error', start, line, col, 'malformed number literal');
    }

    return this.mk(isFloat ? 'float' : 'int', start, line, col);
  }
}

/** Convenience: tokenize a source string. */
export function tokenize(source: string): Token[] {
  return new Lexer(source).tokenize();
}

/**
 * Split source into lines with their token lists (strings/comments kept
 * intact). Used by the formatter so multi-line strings are never touched.
 */
export interface LineInfo {
  /** Line index (0-based). */
  index: number;
  /** Full line text without the trailing newline. */
  text: string;
  /** Tokens that START on this line. */
  tokens: Token[];
  /** True when the line lies inside a multi-line string token. */
  insideString: boolean;
}

export function linesOf(source: string): LineInfo[] {
  const rawLines = source.split('\n');
  const tokens = tokenize(source);
  const lines: LineInfo[] = rawLines.map((text, index) => ({
    index, text, tokens: [], insideString: false,
  }));

  // mark lines touched by multi-line strings as off-limits for the formatter
  for (const t of tokens) {
    if (t.kind === 'string' || t.kind === 'error') {
      const endLine = lineOf(source, t.end);
      if (endLine > t.line) {
        for (let l = t.line; l <= endLine && l < lines.length; l++) {
          lines[l].insideString = true;
        }
      }
    }
  }
  for (const t of tokens) {
    if (t.kind !== 'eof' && t.line < lines.length) lines[t.line].tokens.push(t);
  }
  return lines;
}

function lineOf(source: string, offset: number): number {
  let line = 0;
  for (let i = 0; i < offset && i < source.length; i++) {
    if (source[i] === '\n') line++;
  }
  return line;
}
