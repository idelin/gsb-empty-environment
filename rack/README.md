# RACK-TLP (RFC 8985)

`prescreen.local/ps-0eb0aa9eba/rack` is a zero-dependency Go implementation of
RFC 8985 RACK-TLP loss detection.

Core API:

- `New(Config)` / `Send(seq, endSeq, now)` / `Retransmit(segment, now)`:
  maintain the send queue and 32-bit wrapping `[seq, end_seq)` ranges.
- `OnACK(ack, sacks, now)` / `OnSACK(blocks, now)` / `OnDSACK(block, now)`:
  process receiver feedback and return newly delivered and newly lost
  segments.
- `State()`: expose `RACK.xmit_ts`, `RACK.end_seq`, `RACK.rtt`, `SRTT`,
  `min_rtt`, `reo_wnd`, and `reo_wnd_incr`.
- `PTO()` / `PTODeadline()` / `OnTLPTimer(now)` / `TailLossProbe(now)`:
  single-packet PTO, `WCDelAckT`, `tlp_high_seq`, and TLP outcome tracking.
- `RTODeadline(baseRTO)`: delay RTO arming by `RACK.reo_wnd`.

Run the acceptance tests with:

```sh
go test ./...
```
