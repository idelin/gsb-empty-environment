# Binary Chunked Multipart Stream Parser

Zero-runtime-dependency TypeScript parser for streaming `multipart/form-data`,
`multipart/mixed`, nested multipart bodies, preamble/epilogue padding, folded
MIME headers, and arbitrary binary payloads.

The parser accepts `Uint8Array`, `Buffer`, `ArrayBuffer`, or
`ArrayBufferView` chunks of any size. It never requires a complete message and
never buffers an entire part body.

## Run Tests and Stress

The package has no third-party runtime dependencies. Node.js 23 can run the
TypeScript tests directly:

```sh
npm test
STRESS_MB=100 npm run stress
```

The test suite covers one-byte feeding, fixed/random sharding, boundary-prefix
decoys, CRLF/LF/CR variants, folded headers, nested three-layer messages,
precise error offsets, async iterables, and bounded lookahead.

## Single Boundary Parser

```ts
import { MultipartStreamParser } from './src/index.ts';

const parser = new MultipartStreamParser({
  boundary: '----GatewayBoundary',
  // offsetBase: 0, // Set when parsing a nested body at a known root offset.
  // maxHeaderBytes: 1024 * 1024,
  onEvent: (event) => {
    if (event.kind === 'headers') {
      console.log(event.partIndex, event.headers);
    } else if (event.kind === 'data') {
      writeToUpstream(event.data);
    } else if (event.kind === 'partEnd') {
      console.log('part ended', event.offset, event.closing);
    }
  },
});

for (const chunk of incomingChunks) {
  const events = parser.push(chunk);
  for (const event of events) handle(event);
}

for (const event of parser.end()) handle(event);
```

`push()` and `end()` return the same event objects in order. Every data event
carries an absolute byte `offset`; adjacent data events for one part are
contiguous.

### Events

- `preamble`: exact pre-boundary padding bytes.
- `boundary`: recognized delimiter line, including start and line-end offsets.
- `headers`: complete parsed header fields plus the exact raw header block.
- `data`: a safe binary body fragment.
- `partEnd`: end of one part; `closing` identifies the final close delimiter.
- `epilogue`: bytes after the close delimiter.
- `end`: successful stream completion.

Header fields preserve `name`, unfolded `value`, raw name/value bytes, and
`startOffset` / `nameOffset` / `valueOffset`. Folded headers are marked with
`folded: true`.

## Nested Multipart Parser

```ts
import { NestedMultipartStreamParser } from './src/index.ts';

const parser = new NestedMultipartStreamParser({
  boundary: 'outer-boundary',
  maxDepth: 32,
});

for (const chunk of incomingChunks) {
  for (const event of parser.push(chunk)) {
    console.log(event.depth, event.path, event.kind);
  }
}

parser.end();
```

When a part has a `Content-Type: multipart/*` header with a `boundary`
parameter, the recursive parser automatically feeds that part's body into a
child parser. Events include `depth` and a zero-based `path` such as
`[0, 0, 0]`. Set `recursive: false` to parse only the outer envelope.

Convenience helpers are also exported:

- `parseMultipartBytes(bytes, options)`
- `parseMultipartChunks(chunks, options)`
- `parseMultipartStream(asyncIterable, options)`
- `parseNestedMultipartBytes(bytes, options)`
- `parseNestedMultipartChunks(chunks, options)`
- `parseNestedMultipartStream(asyncIterable, options)`

## Error Offsets

All failures use `MultipartParseError` with stable codes and an absolute
zero-based byte `offset` (plus `byteOffset` and `position` aliases):

- `BOUNDARY_NOT_FOUND`: end of stream or a missing closing boundary.
- `BOUNDARY_LINE_INCOMPLETE` / `INVALID_BOUNDARY_LINE`: malformed delimiter.
- `HEADER_BLOCK_INCOMPLETE` / `INVALID_HEADER`: incomplete or invalid headers.
- `INVALID_HEADER_FOLD`: a continuation line before any header field.
- `NESTING_LIMIT_EXCEEDED`: recursive depth exceeded, with `depth`,
  `maxDepth`, and `path`.
- `HEADER_TOO_LARGE`: optional header limit exceeded.

For nested parsers, child parser offsets are remapped through the parent body
offset, so error offsets remain relative to the original gateway byte stream.

## Streaming and Boundary Safety

- Boundary matching uses a linear KMP anchor over `\n--boundary` and
  `\r--boundary`, plus direct `--boundary` at stream offset zero.
- CRLF, LF, and lone CR line endings are accepted; SP/HT transport padding is
  accepted after a boundary and after a closing `--`.
- A candidate line is fully inspected before commit. Similar prefixes such as
  `--boundaryX`, `--boundary-extra`, `--boundary--junk`, or padded malformed
  lines are treated as body and scanning continues.
- Split markers and split CRLF sequences are retained across chunks without
  losing or duplicating bytes.
- Body scanning retains at most `boundary.length + 3` potential anchor bytes;
  the stress check asserts `parser.lookaheadBytes <= boundary.length * 2` for
  a 32-byte boundary.
- Header blocks are accumulated until their terminating blank line; body
  bytes are emitted as soon as they are proven safe.

The included 100 MB stress run verifies SHA-256 reconstruction for both a
single-layer payload and a 100 MB leaf inside three nested multipart layers.
Observed local runtime was about 0.94 s for the single-layer parser and 3.16 s
for the three-layer recursive path in the benchmark container.
