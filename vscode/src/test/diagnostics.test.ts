import * as assert from 'assert';
import {
  parseDiagLine, parseDiagnostics, parseCliError, isSuccessStdout,
} from '../shared/diagnostics';

describe('diagnostics parsing (real `por check` format)', () => {
  it('parses file:line:col: error: message', () => {
    const d = parseDiagLine('/tmp/x.pooria:3:7: error: undefined name \'foo\'');
    assert.ok(d);
    assert.strictEqual(d!.file, '/tmp/x.pooria');
    assert.strictEqual(d!.line, 3);
    assert.strictEqual(d!.col, 7);
    assert.strictEqual(d!.severity, 'error');
    assert.strictEqual(d!.message, "undefined name 'foo'");
  });

  it('parses paths containing spaces and colons (greedy file match)', () => {
    const d = parseDiagLine('/home/my project/a.pooria:12:1: error: boom: with colon');
    assert.ok(d);
    assert.strictEqual(d!.file, '/home/my project/a.pooria');
    assert.strictEqual(d!.line, 12);
    assert.strictEqual(d!.message, 'boom: with colon');
  });

  it('parses multiple lines and skips noise', () => {
    const stderr = [
      '/a.pooria:1:1: error: first',
      '',
      'some unrelated line',
      '/b.pooria:9:4: error: second',
    ].join('\n');
    const ds = parseDiagnostics(stderr);
    assert.strictEqual(ds.length, 2);
    assert.strictEqual(ds[1].file, '/b.pooria');
  });

  it('extracts CLI-level errors', () => {
    assert.strictEqual(parseCliError("pooria: cannot read '/nope.pooria'\n"), "cannot read '/nope.pooria'");
    assert.strictEqual(parseCliError('nothing here'), null);
  });

  it('recognizes the success line', () => {
    assert.ok(isSuccessStdout('/x.pooria: OK (2 module(s), 5 proto(s))\n'));
    assert.ok(!isSuccessStdout('failed'));
  });
});
