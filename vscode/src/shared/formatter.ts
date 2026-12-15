/**
 * Deterministic POORIA formatter.
 *
 * The formatter is lexer-driven (never regex-only):
 *  - re-indents lines from block structure (then/do/function/attempt/else/
 *    rescue/end and bracket depth), honouring one-liners
 *  - preserves multi-line string contents byte-for-byte
 *  - trims trailing whitespace outside strings
 *  - collapses runs of blank lines, ensures exactly one final newline
 *
 * It never reorders, inserts, or deletes tokens, so semantics cannot change.
 */

import { tokenize, linesOf } from './lexer';

export interface FormatOptions {
  indentSize: number;
}

interface LinePlan {
  /** reindent this line? false for lines inside multi-line strings */
  touchable: boolean;
}

export function formatPoria(text: string, opts: FormatOptions): string {
  const indentSize = Math.max(1, Math.min(8, opts.indentSize));
  const tokens = tokenize(text);
  const lines = linesOf(text);

  // map: line index → tokens starting on it (already in lines[i].tokens)
  // depth tracking state
  let depth = 0;
  let paren = 0;

  const plans: LinePlan[] = lines.map((l) => ({ touchable: !l.insideString }));

  const out: string[] = [];
  let blankRun = 0;

  for (let li = 0; li < lines.length; li++) {
    const line = lines[li];
    if (!plans[li].touchable) {
      out.push(line.text);
      continue;
    }
    const raw = line.text;
    const trimmed = raw.replace(/[ \t]+$/, '');
    if (trimmed.trim() === '') {
      blankRun++;
      if (blankRun <= 1) out.push('');
      continue;
    }
    blankRun = 0;

    // first meaningful token on this line (comments don't count as code)
    const first = line.tokens.find((t) => t.kind !== 'comment');
    let closerAdj = 0;
    if (first && first.kind === 'keyword' &&
        (first.text === 'end' || first.text === 'else' || first.text === 'rescue')) {
      closerAdj = 1;
    } else if (first && first.kind === 'op' &&
               (first.text === '}' || first.text === ')' || first.text === ']')) {
      closerAdj = 1;
    }
    const level = Math.max(0, depth + paren - closerAdj);
    const indent = ' '.repeat(level * indentSize);
    out.push(indent + trimmed.replace(/^[ \t]+/, ''));

    // apply this line's tokens to the depth model
    for (const t of line.tokens) {
      if (t.kind === 'keyword') {
        switch (t.text) {
          case 'then':
          case 'do':
          case 'function':
          case 'attempt':
            depth++;
            break;
          case 'end':
            depth = Math.max(0, depth - 1);
            break;
          case 'else':
            // `else if` closes the branch (the upcoming `then` reopens it);
            // a plain `else` is depth-neutral (close + open)
            if (nextIsIf(line.tokens, t)) depth = Math.max(0, depth - 1);
            break;
          case 'rescue':
            break; // depth-neutral: close attempt body + open rescue body
          default:
            break;
        }
      } else if (t.kind === 'op') {
        if (t.text === '(' || t.text === '[') paren++;
        else if (t.text === ')' || t.text === ']') paren = Math.max(0, paren - 1);
        else if (t.text === '{') depth++;
        else if (t.text === '}') depth = Math.max(0, depth - 1);
      }
    }
    // unbalanced parens that close on later lines: paren already tracked
    // across lines because state persists between iterations
    void tokens;
  }

  // strip leading blank lines, ensure single trailing newline
  while (out.length > 0 && out[0] === '') out.shift();
  while (out.length > 0 && out[out.length - 1] === '') out.pop();
  return out.join('\n') + '\n';
}

function nextIsIf(
  tokens: { kind: string; text: string; start: number }[],
  elseTok: { start: number },
): boolean {
  for (const t of tokens) {
    if (t.start > elseTok.start && t.kind !== 'comment') {
      return t.kind === 'keyword' && t.text === 'if';
    }
  }
  return false;
}
