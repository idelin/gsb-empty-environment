import assert from 'node:assert/strict';
import { test } from 'node:test';
import {
  JsonnetStreamError,
  JsonnetStreamParser,
  collectJsonnetEvents,
  parseJsonnetEvents,
  streamJsonnetEvents,
  type JsonnetEvent,
} from '../src/jsonnet-stream.ts';

const richDocument = [
  'local greeting = "hello\\u0041\\uD83D\\uDE00",',
  '  count = 3;',
  '',
  '{',
  '  default: "foo",',
  "  hidden:: 'bar',",
  '  forced::: "baz",',
  '  deep+: { nested: [1, 2] },',
  "  verbatimSingle: @'it''s',",
  '  verbatimDouble: @"a""b",',
  '  block: |||',
  '    line one',
  '    line two',
  '  |||,',
  '  stripped: |||-',
  '    no final newline',
  '  |||,',
  '  comments: # hash',
  '    // slash',
  '    /* block */,',
  '  conditional: if greeting == "helloA😀" then count else 0,',
  '  function: function(x) { x + count },',
  '  method(x):: x * 2,',
  '  arrayComp: [x * 2 for x in [1, 2, 3] if x > 1],',
  '  objectComp: { [k]: v for k in ["a"] for v in [1] },',
  '  assert: true,',
  '}',
  '',
].join('\n');

function splitBytes(input: string | Uint8Array, sizes: number[]): Uint8Array[] {
  const bytes = typeof input === 'string' ? new TextEncoder().encode(input) : input;
  const chunks: Uint8Array[] = [];
  let offset = 0;
  let sizeIndex = 0;
  while (offset < bytes.length) {
    const size = sizes[sizeIndex % sizes.length];
    const end = Math.min(bytes.length, offset + size);
    chunks.push(bytes.subarray(offset, end));
    offset = end;
    sizeIndex += 1;
  }
  return chunks;
}

function runChunks(chunks: Uint8Array[], emitTokens = true): JsonnetEvent[] {
  const events: JsonnetEvent[] = [];
  const parser = new JsonnetStreamParser({ onEvent: (event) => events.push(event), emitTokens });
  for (const chunk of chunks) parser.push(chunk);
  parser.finish();
  return events;
}

function stringValues(events: JsonnetEvent[]): Map<number, string> {
  const values = new Map<number, string>();
  const data = new Map<number, string[]>();
  for (const event of events) {
    if (event.type === 'string:end' && event.value !== undefined) values.set(event.id, event.value);
    if (event.type === 'string:data') {
      const parts = data.get(event.id) ?? [];
      parts[event.sequence] = event.data;
      data.set(event.id, parts);
    }
  }
  for (const [id, parts] of data) values.set(id, parts.join(''));
  return values;
}

function textValues(events: JsonnetEvent[]): Map<number, string> {
  const values = new Map<number, string>();
  for (const event of events) {
    if (event.type === 'text-block:end' && event.value !== undefined) values.set(event.id, event.value);
    if (event.type === 'text-block:line') {
      const current = values.get(event.id) ?? '';
      values.set(event.id, current + event.text + (event.lineEnding ?? ''));
    }
  }
  return values;
}

function expectStreamError(fn: () => unknown): JsonnetStreamError {
  try {
    fn();
  } catch (error) {
    assert.ok(error instanceof JsonnetStreamError, `expected JsonnetStreamError but got ${String(error)}`);
    return error as JsonnetStreamError;
  }
  assert.fail('expected parser to throw JsonnetStreamError');
}

test('parses a rich document and decodes all literal forms', () => {
  const events = parseJsonnetEvents(richDocument);
  const strings = stringValues(events);
  const endedStrings = events.filter((event): event is Extract<JsonnetEvent, { type: 'string:end' }> => event.type === 'string:end');
  const values = endedStrings.map((event) => strings.get(event.id));

  assert.ok(values.includes('helloA😀'));
  assert.ok(values.includes('bar'));
  assert.ok(values.includes("it's"));
  assert.ok(values.includes('a"b'));

  const texts = textValues(events);
  const textEnds = events.filter((event): event is Extract<JsonnetEvent, { type: 'text-block:end' }> => event.type === 'text-block:end');
  assert.equal(texts.get(textEnds[0].id), 'line one\nline two\n');
  assert.equal(texts.get(textEnds[1].id), 'no final newline');

  const fields = events.filter((event): event is Extract<JsonnetEvent, { type: 'object:field'; phase: 'start' }> => event.type === 'object:field' && event.phase === 'start');
  const byName = new Map(fields.map((field) => [field.name, field]));
  assert.equal(byName.get('default')?.visibility, 'default');
  assert.equal(byName.get('hidden')?.visibility, 'hidden');
  assert.equal(byName.get('forced')?.visibility, 'forced');
  assert.equal(byName.get('deep')?.merge, true);
  assert.equal(byName.get('deep')?.operator, '+:');
  assert.equal(byName.get('method')?.operator, '::');

  assert.ok(events.some((event) => event.type === 'declaration' && event.phase === 'start' && event.scope === 'root'));
  assert.ok(events.some((event) => event.type === 'function' && event.phase === 'start'));
  assert.ok(events.some((event) => event.type === 'conditional' && event.phase === 'start'));
  assert.ok(events.some((event) => event.type === 'comprehension' && event.phase === 'start' && event.container === 'array'));
  assert.ok(events.some((event) => event.type === 'comprehension' && event.phase === 'start' && event.container === 'object'));
  assert.ok(events.some((event) => event.type === 'assert'));
});

test('event sequence is identical for every one-byte split', () => {
  const full = parseJsonnetEvents(richDocument);
  const byteChunks = splitBytes(richDocument, [1]);
  const split = runChunks(byteChunks);
  assert.deepEqual(split, full);
});

test('event sequence is identical for exhaustive small split positions on fixture', () => {
  const fixture = [
    'local x = "a\\uD83D\\uDE00", y = @\'q\'\n;',
    '{',
    '  a: |||\n    alpha\n    beta\n  |||,',
    '  b::: [1, {c: 2}],',
    '  d+: if x then [for z in y if z] else {},',
    '}',
  ].join('\n');
  const full = parseJsonnetEvents(fixture);
  const bytes = new TextEncoder().encode(fixture);

  for (let split = 1; split < bytes.length; split += 1) {
    const events = runChunks([bytes.subarray(0, split), bytes.subarray(split)]);
    assert.deepEqual(events, full, `mismatch at split ${split}`);
  }

  const patterns = [
    [2, 3, 5, 7, 11, 13, 17, 19, 23],
    [1],
    [64],
    [3, 1, 4, 1, 5, 9, 2, 6],
  ];
  for (const sizes of patterns) {
    assert.deepEqual(runChunks(splitBytes(fixture, sizes)), full, `pattern ${sizes.join(',')}`);
  }
});

test('splits inside delimiters, surrogate escapes, and indentation preserve results', () => {
  const document = '{\n  s: "\\uD83D\\uDE00",\n  t: |||\n    ab\n    cd\n  |||\n}\n';
  const fullEvents = parseJsonnetEvents(document);
  const fullStrings = stringValues(fullEvents);
  const fullTexts = textValues(fullEvents);
  const bytes = new TextEncoder().encode(document);
  const criticalOffsets = [
    document.indexOf('|||'),
    document.indexOf('|||', document.indexOf('|||') + 3),
    document.indexOf('\\uD83D'),
    document.indexOf('\\uDE00'),
    document.indexOf('    ab') + 1,
    document.indexOf('    ab') + 2,
  ];

  for (const offset of criticalOffsets) {
    const events = runChunks([bytes.subarray(0, offset), bytes.subarray(offset)]);
    assert.deepEqual(events, fullEvents);
    assert.deepEqual(stringValues(events), fullStrings);
    assert.deepEqual(textValues(events), fullTexts);
  }

  for (const sizes of [[1, 1, 1], [2, 1, 2], [3, 3], [4, 1, 1, 4]]) {
    const events = runChunks(splitBytes(document, sizes));
    assert.deepEqual(events, fullEvents);
  }
});

test('preserves CRLF text block endings and strips final newline with |||-', () => {
  const crlf = 'x: |||\r\n  a\r\n  b\r\n|||,\n';
  const events = parseJsonnetEvents(crlf);
  const values = textValues(events);
  const end = events.find((event) => event.type === 'text-block:end')!;
  assert.equal(values.get(end.id), 'a\r\nb\r\n');

  const stripped = 'x: |||-\n  a\n  b\n|||,\n';
  const strippedEvents = parseJsonnetEvents(stripped);
  const strippedEnd = strippedEvents.find((event) => event.type === 'text-block:end')!;
  assert.equal(textValues(strippedEvents).get(strippedEnd.id), 'a\nb');
});

test('decodes raw UTF-8 sequences when chunks split inside multibyte bytes', () => {
  const source = '{ label: "hé😀-Ω" }';
  const fullEvents = parseJsonnetEvents(source);
  assert.ok([...stringValues(fullEvents).values()].includes('hé😀-Ω'));
  const bytes = new TextEncoder().encode(source);

  for (let split = 1; split < bytes.length; split += 1) {
    const events = runChunks([bytes.subarray(0, split), bytes.subarray(split)]);
    assert.deepEqual(events, fullEvents, `UTF-8 split ${split}`);
  }
  assert.deepEqual(runChunks(splitBytes(source, [1])), fullEvents);
});

test('reports text block indentation failure at first offending byte', () => {
  const source = '{\n  t: |||\n    ok\n  bad\n  |||\n}\n';
  const error = expectStreamError(() => parseJsonnetEvents(source));
  assert.equal(error.code, 'text-block-indentation');
  const expectedOffset = source.indexOf('bad');
  assert.equal(error.offset, expectedOffset);
  assert.equal(error.line, 4);
  assert.equal(error.column, 3);
});

test('reports insufficient indentation when a non-closing line is short', () => {
  const source = 't = |||\n    a\n   b\n|||\n';
  const error = expectStreamError(() => parseJsonnetEvents(source));
  assert.equal(error.code, 'text-block-indentation');
  assert.equal(error.offset, source.indexOf('   b') + 3);
});

test('rejects lone and incomplete surrogate escapes at precise offsets', () => {
  const loneHigh = 's: "\\uD800"';
  const error1 = expectStreamError(() => parseJsonnetEvents(loneHigh));
  assert.equal(error1.code, 'invalid-surrogate');
  assert.equal(error1.offset, loneHigh.indexOf('\\uD800'));

  const loneLow = 's: "\\uDC00"';
  const error2 = expectStreamError(() => parseJsonnetEvents(loneLow));
  assert.equal(error2.code, 'invalid-surrogate');
  assert.equal(error2.offset, loneLow.indexOf('\\uDC00'));

  const badPair = 's: "\\uD83D\\u0041"';
  const error3 = expectStreamError(() => parseJsonnetEvents(badPair));
  assert.equal(error3.code, 'invalid-surrogate');
  assert.equal(error3.offset, badPair.indexOf('\\uD83D'));
});

test('reports unterminated comments and quotes', () => {
  const comment = '/* hello';
  const commentError = expectStreamError(() => parseJsonnetEvents(comment));
  assert.equal(commentError.code, 'unterminated-comment');
  assert.equal(commentError.startOffset, 0);

  const quote = '"abc';
  const quoteError = expectStreamError(() => parseJsonnetEvents(quote));
  assert.equal(quoteError.code, 'unterminated-string');
  assert.equal(quoteError.startOffset, 0);

  const lineCommentAtEof = collectJsonnetEvents(['// still a comment']);
  assert.ok(lineCommentAtEof.some((event) => event.type === 'comment' && event.text === ' still a comment'));
});

test('rejects invalid visibility combinations and bracket mismatches', () => {
  const visibility = '{ x:::: 1 }';
  const visibilityError = expectStreamError(() => parseJsonnetEvents(visibility));
  assert.equal(visibilityError.code, 'invalid-visibility');
  assert.equal(visibilityError.offset, visibility.indexOf('::::') + 3);

  const mismatch = '{ x: 1 ]';
  const mismatchError = expectStreamError(() => parseJsonnetEvents(mismatch));
  assert.equal(mismatchError.code, 'bracket-mismatch');
  assert.equal(mismatchError.offset, mismatch.indexOf(']'));

  const unclosed = '{ x: [1';
  const unclosedError = expectStreamError(() => parseJsonnetEvents(unclosed));
  assert.equal(unclosedError.code, 'unclosed-bracket');
  assert.equal(unclosedError.startOffset, unclosed.indexOf('['));
});

test('stops safely after an error and does not emit document end', () => {
  const events: JsonnetEvent[] = [];
  const parser = new JsonnetStreamParser({ onEvent: (event) => events.push(event) });
  const pushError = expectStreamError(() => parser.push('{ x:::: 1 }'));
  assert.equal(pushError.code, 'invalid-visibility');
  assert.throws(() => parser.finish(), JsonnetStreamError);
  assert.equal(parser.isFailed, true);
  assert.throws(() => parser.push('{}'), JsonnetStreamError);
  assert.throws(() => parser.finish(), JsonnetStreamError);
  assert.equal(events.some((event) => event.type === 'document:end'), false);
});

test('incremental parser accepts chunks produced by a real byte stream boundary', () => {
  const source = richDocument;
  const bytes = new TextEncoder().encode(source);
  const emitted: JsonnetEvent[] = [];
  const parser = new JsonnetStreamParser({ onEvent: (event) => emitted.push(event) });
  for (let offset = 0; offset < bytes.length; offset += 37) {
    parser.push(bytes.subarray(offset, Math.min(bytes.length, offset + 37)));
  }
  parser.finish();
  assert.equal(emitted.at(-1)?.type, 'document:end');
});

test('error code and offset are independent of chunk boundaries', () => {
  const invalidDocuments = [
    '{ x:::: 1 }',
    '{ x: 1 ]',
    '{ x: [1',
    '{\n  t: |||\n    ok\n  bad\n  |||\n}\n',
    's: "\\uD800"',
    's: "\\uDC00"',
    's: "\\uD83D\\u0041"',
    '/* unterminated comment',
    '"unterminated quote',
    '{\n  t: |||\n    a\n   b\n|||\n}\n',
  ];

  for (const source of invalidDocuments) {
    const bytes = new TextEncoder().encode(source);
    const baseline = expectStreamError(() => parseJsonnetEvents(source));

    for (let split = 1; split < bytes.length; split += 1) {
      const parser = new JsonnetStreamParser();
      let error: unknown;
      try {
        parser.push(bytes.subarray(0, split));
        parser.push(bytes.subarray(split));
        parser.finish();
      } catch (caught) {
        error = caught;
      }
      assert.ok(error instanceof JsonnetStreamError, `expected error for ${JSON.stringify(source)} split ${split}`);
      const streamError = error as JsonnetStreamError;
      assert.equal(streamError.code, baseline.code, `code mismatch split ${split} for ${source}`);
      assert.equal(streamError.offset, baseline.offset, `offset mismatch split ${split} for ${source}`);
      assert.equal(streamError.line, baseline.line, `line mismatch split ${split} for ${source}`);
      assert.equal(streamError.column, baseline.column, `column mismatch split ${split} for ${source}`);
    }

    const chunks = splitBytes(source, [1, 2, 3, 5, 8, 13]);
    const parser = new JsonnetStreamParser();
    let error: unknown;
    try {
      for (const chunk of chunks) parser.push(chunk);
      parser.finish();
    } catch (caught) {
      error = caught;
    }
    assert.ok(error instanceof JsonnetStreamError);
    assert.equal((error as JsonnetStreamError).code, baseline.code);
    assert.equal((error as JsonnetStreamError).offset, baseline.offset);
  }
});

test('async event stream reconstructs the same semantic events', async () => {
  const source = 'local x = 1; { a: "x", b:: |||\n  y\n||| }';
  const chunks = splitBytes(source, [7, 1, 13, 3]);
  const collected: JsonnetEvent[] = [];
  for await (const event of streamJsonnetEvents(chunks)) collected.push(event);
  assert.deepEqual(collected, parseJsonnetEvents(source));
});
