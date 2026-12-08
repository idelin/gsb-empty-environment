# Streaming Model-Descriptor Parser

Strict TypeScript, zero third-party runtime dependencies, importable incremental state machine for the nested model service description format described by this task.

The parser consumes `Uint8Array` slices and never retains the complete input. It supports nested `{}` and `<>` blocks, `#` comments, `[extension.key]` field keys, adjacent quoted strings merged across whitespace and line breaks, UTF-8 byte sequences, octal/hex escapes, and adjacent `\uXXXX\uYYYY` surrogate-pair escapes.

## Usage

```ts
import { StreamingConfigParser } from './src/index.ts';

const parser = new StreamingConfigParser({
  maxDepth: 64,
  maxStringBytes: 64 * 1024,
  maxTokenBytes: 64 * 1024,
  emitComments: false,
});

for (const chunk of arrivingByteArrays) {
  const events = parser.push(chunk);
  handleEvents(events);
}

const tailEvents = parser.end();
handleEvents(tailEvents);
```

`push`, `write`, and `feed` accept a `Uint8Array`, including offset-backed `subarray` views. `end` flushes a completed concatenated string or scalar and validates the final block/string state.

Callback and async-stream entry points are also available:

```ts
import { parseConfig, parseEventStream } from './src/index.ts';

const { events } = parseConfig(fileBytes);

for await (const event of parseEventStream(chunkIterable)) {
  console.log(event.type, event);
}
```

## Event Protocol

Canonical `type` values are `block-open`, `field-start`, `scalar`, `string`, `block-close`, and optional `comment`. Every event also exposes `kind`, `event`, and `eventType` with the same canonical value, plus `seq`, `path`, `range`, `byteRange`, `startByte`, `endByte`, `line`, `column`, `endLine`, and `endColumn`.

- `field-start`: decoded key, raw key, `extension`, `separator`, and key range.
- `scalar`: typed `boolean`, `null`, finite `number`, or raw `string` literal.
- `string`: fully merged adjacent string value, `segmentCount`, quote, and the range covering every literal, separator whitespace, and intermediate quote.
- `block-open` / `block-close`: `block: 'brace' | 'angle'`, depth, owner key, and open/close ranges. `block-close` also includes the complete `blockRange`.
- `comment`: emitted only when `emitComments` is enabled.

Byte ranges are zero-based and half-open (`[startByte, endByte)`). `line` is one-based. `column` is a one-based byte column; `charColumn` and `utf16Column` provide Unicode code-point and UTF-16 columns.

Parse failures throw `ConfigParseError` with stable `code`, `byteOffset`, `line`, `column`, and `range`. Events emitted before a failure are also available through the listener and `error.precedingEvents`.

## Streaming Guarantees

- Byte-by-byte, fixed-size, random, and arbitrary two-way chunk feeds produce deep-equal event sequences and identical error locations when run with separate parser instances.
- Chunk boundaries inside inter-string whitespace/newlines, escape digits, a surrogate escape pair, UTF-8 sequences, or nested block delimiters are held in explicit state.
- Block tracking is iterative with an explicit stack; the default and maximum nesting depth is 64.
- Key/scalar staging and decoded string staging are bounded to 64 KiB by default.
- Value-position bare scalars are accumulated through the current line, so spaced comparisons such as `cpu > 80` and `a >= b && c >> d` remain scalar text. An angle `>` closes a block at a line/statement boundary or end of input; otherwise the chunk-safe candidate state treats it as a comparison operator.

## Validation

```sh
npm test
npm run typecheck
```

The test suite covers the representative descriptor, exact ranges, single-byte/random/two-way slice equivalence, error parity, depth and size boundaries, offset views, callbacks, aliases, async iteration, and optional comments.
