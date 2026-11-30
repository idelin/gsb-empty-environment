# h2flow

Zero-dependency, importable Go primitives for HTTP/2 transport flow control,
BDP receive-window autotuning, and fair multi-stream scheduling.

```go
import h2flow "prescreen.local/ps-39f880829e"
```

The package is transport-neutral: it models DATA, SETTINGS, PING,
WINDOW_UPDATE, and RST_STREAM frames and leaves HPACK/HTTP semantics to the
calling RPC stack.

## Send flow control

`SendFlowController` maintains independent connection and stream send windows.

- `Grant` returns and atomically debits
  `min(connectionWindow, streamWindow, maxFrameSize)`.
- `SendData` enforces an exact frame size and rejects oversized frames.
- `UpdateInitialWindowSize` applies `delta = new - old` to every registered
  open or half-closed stream. A resulting negative stream window is legal;
  DATA stays blocked until `WINDOW_UPDATE` restores positive credit.
- Zero increments produce `PROTOCOL_ERROR`.
- An increment or SETTINGS change that would raise a window above `2^31-1`
  produces a stream- or connection-level `FLOW_CONTROL_ERROR`. SETTINGS
  overflow is connection-level per RFC 9113 Section 6.9.2.

```go
flow := h2flow.NewSendFlowController(65535, 16384)
_ = flow.OpenStream(1)

n, err := flow.Grant(1, 32<<10) // n <= 16384 and both windows
if n > 0 {
    // send one DATA frame containing n bytes
}
_ = err
```

## Receive flow control

`ReceiveFlowController` keeps two quantities per stream and for the connection:

- `unconsumed`: bytes that arrived but have not been consumed by the
  application.
- `pendingUpdate`: consumed bytes whose quota has not yet been returned to the
  peer.

`Consume` emits a WINDOW_UPDATE only when pending quota reaches one quarter of
the current target window by default. `ReceiveData` checks both windows before
mutating state and immediately returns a `FlowControlError` on overrun.

```go
rx, _ := h2flow.NewReceiveFlowControllerWithConfig(h2flow.ReceiveConfig{
    InitialWindowSize:      256 << 10,
    ConnectionWindow:       1 << 20,
    MaxStreamWindow:        16 << 20,
    MaxConnectionWindow:    16 << 20,
    UpdateThresholdDivisor: 4,
})
_ = rx.OpenStream(1)
_ = rx.ReceiveData(1, 8<<10)
frames, _ := rx.Consume(1, 8<<10) // no update until 1/4 target is consumed
```

`FlushStream`, `FlushConnection`, and `FlushAll` expose explicit batching
flushes. `GrowStreamWindow` and `GrowConnectionWindow` implement dynamic
receive-window expansion for existing streams.

## BDP autotuning

`BDPEstimator` accepts PING samples only while the connection has been
continuously marked window-limited. It accumulates DATA throughput during the
round trip, smooths bandwidth and RTT with an EWMA, and computes:

```text
target = clamp(gain * smoothedBandwidth * smoothedRTT, minWindow, maxWindow)
```

The target is monotonic: it expands toward `maxWindow` and never shrinks.
`AdjustReceiveWindows` synchronizes a receiver and returns, in priority order:

1. `SETTINGS_INITIAL_WINDOW_SIZE` for future streams.
2. A connection-level `WINDOW_UPDATE`.
3. Per-stream `WINDOW_UPDATE` frames for existing streams.

```go
est := h2flow.NewBDPEstimator(h2flow.BDPConfig{
    MinWindow: 64 << 10,
    MaxWindow: 16 << 20,
    Gain:      2,
    Smoothing: 0.25,
})
est.SetWindowLimited(true, now)
est.PingSent(pingID, now)
est.ObserveData(h2flow.DirectionReceive, bytes, now.Add(rtt/2), true)
update, ok := est.PingAck(pingID, now.Add(rtt))
_ = update
_ = ok
frames, _ := est.AdjustReceiveWindows(rx)
```

## Scheduler

`Scheduler` combines flow-control-aware DATA emission with admission control
and smooth weighted round robin.

- At most `MAX_CONCURRENT_STREAMS` admitted streams.
- PING, SETTINGS, RST_STREAM, and WINDOW_UPDATE always precede DATA.
- A stream with a non-positive send window is suspended and excluded from the
  WRR total, so it cannot consume a scheduling turn.
- `OnWindowUpdate` and `OnInitialWindowSize` wake streams whose windows become
  positive.
- Large payloads are sliced using the live flow-control limits.

```go
flow := h2flow.NewSendFlowController(65535, 16384)
s := h2flow.NewScheduler(1000, flow)
_ = s.Admit(1, 3) // WRR weight 3
_ = s.Admit(3, 1)
_ = s.EnqueueData(1, payload)
_ = s.EnqueueControl(h2flow.PingFrame(1, false))
frame, _ := s.Next(ctx)
```

## Validation

```sh
go test ./...
go test -race ./...
go vet ./...
```

The unit suite covers negative-window recovery, `2^31-1` overflow rejection,
delayed receive updates, BDP growth under high bandwidth/high RTT, control
priority, blocked-stream suspension, admission limits, and weighted fairness.
