import * as assert from 'assert';
import {
  parseDiagLine, parseDiagnostics, parseCliError, isSuccessStdout,
} from '../shared/diagnostics';

describe('diagnostics parsing (real `por check` format)', () => {
  it('parses file:line:col: error: message', () => {
    const d = parseDiagLine('/tmp/x.por:3:7: error: undefined name \'foo\'');
    assert.ok(d);
    assert.strictEqual(d!.file, '/tmp/x.por');
    assert.strictEqual(d!.line, 3);
    assert.strictEqual(d!.col, 7);
    assert.strictEqual(d!.severity, 'error');
    assert.strictEqual(d!.message, "undefined name 'foo'");
  });

  it('parses paths containing spaces and colons (greedy file match)', () => {
    const d = parseDiagLine('/home/my project/a.por:12:1: error: boom: with colon');
    assert.ok(d);
    assert.strictEqual(d!.file, '/home/my project/a.por');
    assert.strictEqual(d!.line, 12);
    assert.strictEqual(d!.message, 'boom: with colon');
  });

  it('parses multiple lines and skips noise', () => {
    const stderr = [
      '/a.por:1:1: error: first',
      '',
      'some unrelated line',
      '/b.por:9:4: error: second',
    ].join('\n');
    const ds = parseDiagnostics(stderr);
    assert.strictEqual(ds.length, 2);
    assert.strictEqual(ds[1].file, '/b.por');
  });

  it('extracts CLI-level errors', () => {
    assert.strictEqual(parseCliError("pooria: cannot read '/nope.por'\n"), "cannot read '/nope.por'");
    assert.strictEqual(parseCliError('nothing here'), null);
  });

  it('recognizes the success line', () => {
    assert.ok(isSuccessStdout('/x.por: OK (2 module(s), 5 proto(s))\n'));
    assert.ok(!isSuccessStdout('failed'));
  });
});
