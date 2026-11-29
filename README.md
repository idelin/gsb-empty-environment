# JetStream Consumer State Machine

Zero-dependency, importable Go implementation of an in-memory JetStream stream and pull-consumer state machine.

The package is `jetstream` at the module root (`prescreen.local/ps-590bd5653a`).

## Quick Start

```go
clock := NewFakeClock(time.Now())
stream, _ := NewStreamWithClock(StreamConfig{
    Name:     "ORDERS",
    Subjects: []string{"orders.*", "audit.>"},
    MaxMsgs:  10_000,
}, clock)

_, _ = stream.AddMsg("orders.created", []byte("order-1"))

consumer, _ := NewConsumer(stream, ConsumerConfig{
    Name:          "billing",
    FilterSubject: "orders.created",
    AckWait:       30 * time.Second,
    MaxAckPending: 100,
    MaxDeliver:    5,
    BackOff:       []time.Duration{time.Second, 5 * time.Second, 30 * time.Second},
})

messages, _ := consumer.Pull(PullRequest{
    Batch:    10,
    MaxBytes: 1 << 20,
    Expires:  time.Second,
})
for _, msg := range messages {
    // Process, then explicitly acknowledge.
    _ = msg.Ack()
}
```

## Stream Storage

- Monotonic `stream_seq` values that are never reused by `Delete`, `TruncateBefore`, or `Purge`.
- NATS subject matching: literal tokens, `*` for one token, trailing `>` for one or more tokens.
- Limits and retention: `MaxMsgs`, `MaxBytes`, `MaxAge`, `MaxMsgSize`, `DiscardOld`, `DiscardNew`.
- Retention policies: `LimitsPolicy`, `InterestPolicy`, and `WorkQueuePolicy`.
- Delete/purge/truncate APIs and point-in-time `StreamState`.

## Consumer Semantics

- `DeliverAll`, `DeliverLast`, `DeliverLastPerSubject`, `DeliverByStartSequence`, and `DeliverByStartTime`.
- Independent, contiguous `consumer_seq` values mapped to underlying `stream_seq` values. `Mapping` exposes the history.
- `AckExplicit` and `AckAll` policies. `AckUpTo` always performs cumulative acknowledgement for a consumer sequence, deleting every in-flight entry at or below it and releasing all corresponding `MaxAckPending` slots.
- `Nak`/`NakWithDelay`/`AckNak` return a message to the retry queue and increase `NumDelivered` on the next delivery.
- `InProgress`/`AckProgress` reset the current acknowledgement deadline without increasing `NumDelivered`.
- `Term`/`AckTerm` permanently finish a message, release its credit, and emit an `ACK_TERM` advisory.
- `MaxDeliver` removes a message from the in-flight and retry tables and emits `MAX_DELIVERIES`.
- `BackOff[k]` is the wait before redelivery attempt `k+1`; it replaces `AckWait` on a per-attempt basis.
- `Pull` honors `Batch`, `MaxBytes`, and `Expires`. A full `MaxAckPending` window blocks further delivery; an outstanding pull wakes when an acknowledgement frees credit or a publish arrives.

## Ordered Consumers

`ConsumerConfig.Ordered` limits delivery to one in-flight stream message and continuously repairs its cursor. If the next stream sequence was deleted or truncated, the consumer scans forward from the last completed stream sequence plus one. `CheckConsumerSequence` provides the same repair hook for delivery bridges that detect an externally observed consumer-sequence gap. `ORDERED_CONSUMER_REBUILT` advisories report repairs.

## Determinism and Tests

`FakeClock` controls stream timestamps, `AckWait`, `BackOff`, retries, and pull expiry without sleeping. The test suite covers:

- `AckAll` window release and `MaxAckPending` backpressure.
- `AckProgress` deadline renewal without a delivery-count increase.
- Exact `BackOff` delays and explicit `Nak` delay override.
- `MaxDeliver` termination, slot release, and advisories.
- Ordered consumer stream truncation/deletion recovery and consumer-sequence gap checks.
- Pull batching, byte limits, expiry, cancellation, and wake-on-publish.
- Wildcard filtering and limit/interest/work-queue retention.

```sh
go test ./...
go test -race ./...
```
