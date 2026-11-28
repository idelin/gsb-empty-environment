# quorum

Zero-dependency Go state machine for quorum-queue consumer scheduling and
dead-letter flow. The package models the server-side rules around replicated
indexes, single active consumer (SAC), prefetch, consumer priority, delivery
limits, TTL, overflow, `x-death`, and at-least-once dead-letter confirmation.

Module import:

```go
import quorum "prescreen.local/ps-014b29e6bc"
```

## Quick start

```go
broker := quorum.NewBroker()

_, _ = broker.DeclareQueue(quorum.QueueConfig{Name: "orders.dlq"})
_ = broker.DeclareExchange("orders.dlx")
_ = broker.Bind("orders.dlx", "dead", "orders.dlq")

queue, _ := broker.DeclareQueue(quorum.QueueConfig{
    Name:                   "orders",
    SAC:                    true,
    DeliveryLimit:          3,
    MaxLength:              100_000,
    Overflow:               quorum.OverflowDropHead,
    DeadLetterExchange:     "orders.dlx",
    DeadLetterRoutingKey:   "dead",
    DeadLetterConfirmation: quorum.DeadLetterConfirmAuto,
})

_, _ = queue.RegisterConsumer(quorum.ConsumerConfig{
    ID: "worker-a", Priority: 10, Prefetch: 64,
})

_, _ = queue.Publish(quorum.Message{Body: []byte("order-1")})
deliveries := queue.Dispatch()
if len(deliveries) > 0 {
    _, _ = queue.Ack(deliveries[0].ConsumerID, deliveries[0].Tag, false)
}
```

## Scheduling invariants

- Every new message gets a monotonically increasing immutable `Index`.
  Requeueing keeps the original index; the ready slice defines visible order.
- `SAC` elects one active consumer by `(priority DESC, register_seq ASC)`.
  Only that consumer receives messages. A consumer that registers with a
  higher rank can take over while the current active consumer has no
  unacknowledged deliveries. Cancel and disconnect always roll back in-flight
  messages in delivery-tag order, increment `DeliveryCount`, prepend survivors
  to the queue head, and elect the next active consumer.
- Normal mode serves the highest priority consumer with free prefetch capacity.
  Consumers at the same priority rotate round-robin. A lower priority consumer
  is not served while a higher priority consumer still has capacity.
- `Prefetch <= 0` means unlimited. A positive value is a hard cap on that
  consumer's unacknowledged deliveries.
- `Ack(tag, multiple=true)` acknowledges every delivery up to and including
  `tag`; tag `0` acknowledges all outstanding deliveries for that consumer.

## Delivery and dead-letter rules

- `DeliveryCount` starts at zero. `Nack(requeue=true)` and consumer
  disconnect/cancel increment it before checking the limit. A message is
  dead-lettered as `delivery_limit` only when
  `DeliveryCount > DeliveryLimit`. `DeliveryLimit == 0` means unlimited.
- `Nack`/`Reject(requeue=false)` dead-letters immediately as `rejected` and
  does not increment the retry count.
- Ready messages can expire by per-message or queue-default TTL. In-flight
  messages are never expired. Expiry dead-letters as `expired`.
- `max-length` and `max-length-bytes` count ready messages only. In-flight
  messages never count and are never evicted. `drop-head` evicts the oldest
  ready message (dead-lettering as `maxlen`); `reject-publish` returns
  `ErrQueueFull` for a publish that would exceed a limit.
- Dead-letter routing uses a direct exchange and the configured
  `DeadLetterRoutingKey` (falling back to the message routing key).
- `x-death` is present in both `Message.XDeath` and
  `Message.Headers["x-death"]`. Entries merge by `(queue, reason)` by adding
  `count` and replacing `time`.
- Before routing, any target queue already present in the message's x-death
  path is excluded. A self-route or an all-targets-visited route is dropped
  immediately, which breaks dead-letter cycles.

## At-least-once dead-letter confirmation

`DeadLetterConfirmAuto` is the default: target persistence is modeled as
synchronous and the source is removed in the same broker critical section.

For an observable crash boundary, use `DeadLetterConfirmManual`:

1. A dead-letter transition stages target messages without making them ready.
2. The source message remains resident as `pending-dead-letter`.
3. `Broker.PendingDeadLetters()` or `Queue.PendingDeadLetters()` exposes the
   recoverable transaction.
4. `ConfirmDeadLetter(id)` atomically makes every target message ready and
   removes the source message.
5. `RollbackDeadLetter(id)` discards staged targets and restores the source
   message to the queue head.

This ensures the source dead-letter entry is never deleted before the target
write is confirmed.

## Inspection

`Queue.Snapshot()` returns ready, in-flight, pending dead-letter state,
consumer views, ready byte count, active consumer, and last replicated index.
`Queue.ReadyMessages()` and `Queue.InFlightDeliveries()` expose ordered
snapshots for tests and operational tooling.

Run the acceptance suite with:

```sh
go test -race ./...
```
