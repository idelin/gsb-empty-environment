# SBE 2.0 Streaming Parser

`package sbe` is a pure Go standard-library, schema-driven decoder for FIX
Simple Binary Encoding 2.0 streams. It supports arbitrary byte segmentation,
forward-version block extension skipping, recursive repeating groups, bitsets,
composites, null sentinels, and length-prefixed variable data.

## Entry points

- `ParseSchemaXML([]byte)` compiles the common SBE XML schema subset.
- `NewSchema`, `Schema.AddMessage`, `Message`, `Group`, and `Field` build a
  schema programmatically.
- `Decode(reader, schema, handler, options...)` parses from any `io.Reader`;
  `io.Reader` segmentation is handled internally.
- `DecodeRegistry` resolves multiple frame schema IDs.
- `NewStream` / `StreamParser.Feed` accepts arbitrary push chunks and `Close`
  waits for terminal decoding.
- `Handler` receives typed `Frame`, `FieldEvent`, `GroupEvent`,
  `ExtensionEvent`, and `VarEvent` callbacks. Embed `BaseHandler` and override
  only the events needed.

Payload pointers passed to `Handler` are borrowed from the decoder and reused
between events. Retain values with `FieldEvent.Clone` or `VarEvent.Clone`, or
copy the required bytes immediately.

## Offset and error contract

All offsets are absolute byte offsets from the start of the stream.

- Truncated reads report `ErrTruncated` at the first absent byte.
- Unknown schema/template IDs report the corresponding header field offset.
- Declared root/group blocks shorter than the visible base layout report
  `ErrBlockTooSmall` at the block-length prefix.
- Group counts above `Options.MaxGroupCount` or `Group.MaxCount` report
  `ErrGroupCountOutOfRange` at the count prefix.
- Nesting above `Options.MaxDepth` reports `ErrDepthLimit` at the nested group
  header.
- Invalid variable lengths report `ErrInvalidLength` at the length prefix.

The parser stops at the first error and returns `*ParseError`; no later event
is delivered.

## Options

- `WithPaths(true)` populates human-readable `Path` strings; default is false
  for maximum throughput and minimum allocation.
- `WithMaxDepth`, `WithMaxGroupCount`, and `WithMaxVarBytes` set safety bounds.
- `WithBufferSize` sets the internal read window.

## Verification

Run:

```sh
go test ./... -count=1
go test ./sbe -count=1 -race
GOMAXPROCS=1 go test ./sbe -run '^$' -bench 'BenchmarkDecodeMarketGroupsNoPaths|BenchmarkDecodeRichNoPaths' -benchtime=2s
SBE_STRESS=1 GOMAXPROCS=1 go test ./sbe -run 'TestStressOneGBResource' -v
```

Observed on an Apple M1 Pro with `GOMAXPROCS=1`:

- Typical 30-byte root plus 16-entry nested group benchmark: about 350–380
  MiB/s.
- The richer nested/bitset/variable fixture with borrowed buffers: about
  330–340 MiB/s.
- One GiB repeated rich stream: about 320–357 MiB/s, peak `rusage` RSS about
  10 MiB and post-GC live heap below 100 KiB in the stress test.

The test suite compares every event, decoded value, and offset for chunk sizes
1 through 80 plus deterministic random chunking and one-byte `Feed` streams.
It also truncates every prefix of two complete fixture messages and asserts the
reported offset equals the prefix length.
