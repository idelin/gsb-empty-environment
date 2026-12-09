# `kdl` Streaming Parser

The root Go module provides a zero-dependency, importable KDL 2.0 streaming
parser package named `kdl` (`go 1.22`, standard library only).

## Quick start

```go
import "formal.local/w10-ded5f21cc6"

events, err := kdl.Collect(data)
if err != nil {
    var parseErr *kdl.ParseError
    if errors.As(err, &parseErr) {
        // parseErr.Position.Offset / Line / Column are byte-accurate.
    }
}

collector := &kdl.EventCollector{}
parser := kdl.NewParser(collector.Handle)
for _, chunk := range chunks {
    if err := parser.Feed(chunk); err != nil {
        return err
    }
}
if err := parser.Close(); err != nil {
    return err
}

err = kdl.ParseReader(file, func(event kdl.Event) {
    switch event.Kind {
    case kdl.EventNodeStart:
        _ = event.Node.Name
    case kdl.EventType:
        _ = event.Type.Name
    case kdl.EventArgument:
        _ = event.Argument.Value.Text
    case kdl.EventProperty:
        _ = event.Property.Key
    case kdl.EventNodeEnd:
        _ = event.NodeEnd.Name
    }
})

doc, err := kdl.ParseDocument(data)
```

`Parser` also implements `io.Writer`, so `io.Copy(parser, reader)` works. Call
`Close` after the final write to validate EOF state.

## Event and coordinate model

- Supports nested block comments, line comments, `/-` node/entry/property/
  children-block comments, variable-hash raw strings, single and triple-quoted
  strings, strict closing-prefix dedentation, escapes and whitespace escapes,
  backslash line continuation, node/value type annotations, bare string words,
  numbers, and `#true`, `#false`, `#null`, `#nan`, `#inf`, `#-inf`.
- `Position.Offset` is a zero-based byte offset. `Line` is one-based.
  `Column` is a one-based byte column; `RuneColumn` is the UTF-8 code-point
  column.
- `EventProperty.Occurrence` is the one-based occurrence of a key on its node;
  `Replaces` marks a duplicate-key upsert. Applying property events in order
  gives KDL's rightmost-wins deduplicated map. `EventNodeEnd.Properties`
  contains the final deduplicated property records.
- `ParseError.Kind` includes `bad-indent`, `unclosed-comment`,
  `bad-line-continuation`, `dangling-slashdash`, `unterminated-string`, and
  `unclosed-children`. `Position` is the first detected violating byte;
  `Start` records the relevant construct opening.

## Validation

```sh
go test ./... -count=1
go test -race ./...
go test -run='^$' -fuzz=FuzzParserStreamingNoCrash -fuzztime=30s ./...
go test -run='^$' -bench 'Benchmark' -benchtime=1s -cpu=1 ./...
```

The test suite compares one-shot, fixed-size (1 through 64 bytes), deterministic
random-chunk, and byte-by-byte event streams. It also checks precise malformed
positions, cross-chunk error stability, 5,000-level nesting, and extended
fuzzing without panics.
