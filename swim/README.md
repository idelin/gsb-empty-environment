# SWIM + Lifeguard membership engine

`swim` is a Go standard-library-only, transport-independent implementation of
SWIM with the HashiCorp Lifeguard enhancements. It is intended to be embedded
in a cluster control plane.

## Package layout

- `types.go`: `Alive`, `Suspect`, `Dead`, `Left`, `Incarnation` merge rules,
  protocol envelopes and observable events.
- `engine.go`: probe rounds, direct Ping, `Ping-Req` indirect probing, Ack/Relay
  correlation, suspicion timers, self-refutation and piggyback handling.
- `health.go`: Local Health Awareness saturating score and proportional
  interval/timeout multiplier.
- `dogpile` policy in `config.go`: logarithmic confirmation acceleration with
  `[MinTimeout, MaxTimeout]` bounds.
- `gossip.go`: coalesced bounded broadcast queue, `lambda * log(N)`
  transmission budget and recipient-aware Buddy selector.
- `udp.go`: optional JSON-over-UDP transport.
- `sim/`: deterministic discrete-event network and pausable `World` used by
  the simulation tests.

## Conflict rule

A rumor with a higher `Incarnation` always replaces the local record. At the
same incarnation, precedence is `Dead > Suspect > Alive`; `Left` is treated as
a terminal voluntary state and is replaced only by a later incarnation.

When a node receives a `Suspect` rumor for itself at its current incarnation,
it increments its own incarnation, records a Lifeguard self-refutation penalty
and enqueues/broadcasts an `Alive` refutation. Every outgoing envelope also
carries the sender's current incarnation as a direct liveness vector.

## Probe and Lifeguard behavior

1. Each round sorts then shuffles eligible members and sends one direct `Ping`.
2. On direct timeout, the engine records an LHA penalty and asks `k` shuffled
   helpers with `Ping-Req` to probe the target through relayed `Ping`/`Ack`.
3. If no successful relay Ack arrives before the indirect window, the target
   becomes `Suspect` and a reporter-tagged rumor enters the gossip queue.
4. Distinct reporter IDs feed the Dogpile policy. New independent confirmers
   recompute a logarithmically shortened deadline inside the configured bounds.
5. LHA penalties from probe timeouts, self-refutations and late inbound
   Probe processing raise the health score; successful probes recover it.
   The score linearly stretches probe interval, direct timeout and indirect
   timeout up to `HealthConfig.MaxMultiplier`.
6. Every carrier message attaches a bounded batch. A `Suspect` rumor addressed
   to the message destination is selected first; the engine also synthesizes
   this Buddy update from current membership state, so queue budget exhaustion
   cannot suppress the direct notification.
7. Each coalesced rumor is sent at most
   `ceil(lambda * log_base(N))` times before eviction.

## Tests

```sh
go test ./... -count=1
```

The discrete simulation tests cover:

- higher-incarnation/state precedence and queue/Dogpile/health policy;
- self `Suspect` reception and incarnation `Alive` refutation propagation;
- network partition creation, cross-group `Suspect` observation and recovery
  to all-`Alive` after healing;
- a paused local node accumulating late-Probe LHA penalties while declaring no
  false failures;
- independent Dogpile confirmation sequence shortening and cluster-wide
  convergence to `Dead` for an isolated target;
- an optional loopback UDP test, skipped when the sandbox forbids sockets.

## Embedding with UDP

```go
resolver := swim.StaticResolver{
    "node-2": "127.0.0.1:9002",
}
transport, err := swim.NewUDPTransport("127.0.0.1:9001", resolver)
if err != nil {
    log.Fatal(err)
}

cfg := swim.DefaultConfig("node-1")
cfg.ProbeK = 3
engine, err := swim.New(cfg)
if err != nil {
    log.Fatal(err)
}
engine.SetTransport(transport)
engine.AddMember(swim.Member{ID: "node-2", Addr: "127.0.0.1:9002"})

ctx, cancel := context.WithCancel(context.Background())
defer cancel()
defer transport.Close()
go transport.Serve(ctx, engine)
go engine.Run(ctx)
```

For a custom control-plane carrier, implement `swim.Transport` and call
`engine.Enqueue` from the receive path. For deterministic tests or custom
schedulers, call `engine.Step(now)` directly instead of `Run`.
