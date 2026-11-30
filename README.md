# RFC 9113 HTTP/2 state-machine core

This module provides an importable Go implementation of the RFC 9113
connection and stream state machines for reverse proxies and transport
gateways. It intentionally does not decode or encode HPACK. Input consists of
structured frame fields and already-extracted header-block fragments.

Package import path:

```go
import http2 "prescreen.local/ps-4ab109d2cf"
```

## Quick start

```go
conn := http2.NewServerConn()

// HEADERS without END_HEADERS starts an atomic header block.
if err := conn.ProcessFrame(http2.HeadersF(1, 0, blockPart1)); err != nil {
    // A PING, SETTINGS, or any frame for another stream here would produce a
    // connection-level PROTOCOL_ERROR.
}
if err := conn.ProcessFrame(http2.ContinuationF(1, true, blockPart2)); err != nil {
    return err
}

for _, block := range conn.TakeHeaderBlocks() {
    // Decode block.Fragments with the application's HPACK implementation.
    _ = block
}
```

Incoming peer settings are processed through the normal frame path:

```go
err := conn.ProcessFrame(http2.SettingsF(
    http2.Setting{ID: http2.SettingInitialWindowSize, Value: 0},
))
```

Locally generated DATA consumes both connection and stream send windows. A
flow-control pause does not close the stream, so a later `WINDOW_UPDATE` can
resume it:

```go
err := conn.SendData(streamID, payload, false)
if e, ok := http2.AsError(err); ok && e.Code == http2.ErrCodeFlowControl {
    // Wait for WINDOW_UPDATE, then retry.
}
```

## Covered protocol rules

- All seven stream states: `idle`, `reserved (local)`, `reserved (remote)`,
  `open`, `half-closed (local)`, `half-closed (remote)`, and `closed`.
- Client-odd/server-even stream identifiers, strictly increasing identifiers,
  and implicit closure of lower-numbered idle streams in the same direction.
- Atomic `HEADERS`/`PUSH_PROMISE`/`CONTINUATION` sequences. Any other frame
  received before `END_HEADERS`, including connection-control and other-stream
  frames, terminates the connection with `PROTOCOL_ERROR`.
- `END_STREAM`, `RST_STREAM`, idle/closed-stream frame handling, and bounded
  discard tolerance for frames already in flight after a locally sent
  `RST_STREAM`.
- Independent connection and stream send/receive windows. Zero
  `WINDOW_UPDATE` increments are `PROTOCOL_ERROR`; window overflow above
  `2^31-1` is `FLOW_CONTROL_ERROR`.
- `SETTINGS_INITIAL_WINDOW_SIZE` deltas adjust existing `open` and
  `half-closed (remote)` stream send windows only. Negative windows are legal
  and freeze DATA until `WINDOW_UPDATE` restores credit. The connection send
  window is not changed by this setting.
- Received GOAWAY values must be non-increasing. New streams above the latest
  limit are rejected while existing streams at or below it can finish.

## Error classification

`ProcessFrame` returns `nil` for accepted or ignorable frames. Protocol
failures are returned as `*http2.Error`:

```go
type Error struct {
    Scope    ErrorScope // ScopeConnection or ScopeStream
    Code     ErrorCode  // PROTOCOL_ERROR, FLOW_CONTROL_ERROR, ...
    StreamID uint32
    Reason   string
}
```

Use `IsConnectionError`, `IsStreamError`, `ErrorCodeOf`, or `AsError` when
constructing GOAWAY or RST_STREAM responses. Connection errors are terminal
and are returned by subsequent calls. Stream errors close only the affected
stream and leave the connection usable.

## API notes

- `ProcessFrame`, `ReceiveFrame`, `HandleFrame`, and `Process` are equivalent
  receive entry points.
- `OpenStream` creates a locally initiated open stream. `SendHeaders`,
  `SendPushPromise`, `SendContinuation`, `SendData`, `SendRSTStream`,
  `SendWindowUpdate`, `SendSettings`, and `SendGoAway` provide local state
  transitions.
- `StreamState`, `Stream`, and `IsImplicitlyClosed` expose the encoded state,
  including streams closed implicitly by a higher identifier.
- `Conn` is not safe for concurrent use; serialize frame processing or guard it
  with a mutex.
- Reset in-flight tolerance is bounded (16 frames by default) and configurable
  with `WithResetInFlightTolerance`. Discarded DATA still consumes connection
  receive-window credit.

## Validation

```sh
go test ./...
go vet ./...
```

The test suite covers interrupted continuation sequences, negative-window
freeze/recovery, both stream and connection window overflow, implicit idle
stream closure, stream/connection error scopes, and repeated GOAWAY draining.
