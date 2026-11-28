# SCTP Multi-Stream Reassembly, SACK and PR-SCTP Core

Zero-dependency, header-only C++17 transport state core implementing the
SCTP (RFC 9260) receiver/sender pieces that differ most from TCP:

- RFC 1982 serial arithmetic for 32-bit `TSN` and 16-bit `SSN`, including
  natural wraparound.
- Per-stream ordered (`U=0`) and unordered (`U=1`) message reassembly for
  `B`/`E` fragment chains, including out-of-order fragment arrival.
- Out-of-order TSN receive window, payload-byte `a_rwnd` accounting, merged
  Gap Ack Blocks and Duplicate TSN reporting.
- SACK processing, missing-report counting, and fast retransmit on the third
  missing report.
- PR-SCTP (RFC 3758) timed reliability, minimal `FORWARD-TSN` construction,
  and receiver-side discard of partially reassembled abandoned messages.
- Network-order codecs for DATA, SACK and FORWARD-TSN chunks.

The library performs no I/O, allocation policy beyond standard containers, or
platform-specific calls. It can be embedded directly into a telecom or
realtime transport data path.

## Build and Test

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The test target is compiled with:

```sh
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## Receiver

```cpp
#include "sctp/sctp_core.hpp"

sctp::ReceiverConfig config;
config.initial_tsn = peer_initial_tsn;
config.receive_window_bytes = 256U * 1024U;
sctp::Receiver receiver(config);

sctp::DataChunk chunk = /* decoded peer DATA chunk */;
sctp::ReceiveResult result = receiver.receive_data(chunk);
for (sctp::Message& message : result.delivered) {
    deliver_to_application(message.stream_id, message.ppid,
                           std::move(message.payload));
}

sctp::SackChunk sack = receiver.generate_sack();
send_network_order(sctp::encode_sack(sack));
```

`make_sack()` is a non-consuming snapshot. `generate_sack()` also clears the
current Duplicate TSN list, matching SACK emission semantics. Ordered
messages that are complete but blocked by an earlier missing `SSN` remain in
the reassembly buffer until their turn; other streams continue to deliver
independently.

## Sender

```cpp
sctp::SenderConfig config;
config.initial_tsn = local_initial_tsn;
config.max_payload_per_chunk = 1200U;
sctp::Sender sender(config);

auto sent = sender.send_message(payload, sctp::SendOptions{
    stream_id, /* unordered = */ false, ppid, /* lifetime_ms = */ 250U
}, now_ms);
for (const sctp::DataChunk& chunk : sent.chunks) {
    send_network_order(sctp::encode_data_chunk(chunk));
}

// Feed a decoded SACK back into the state machine.
sctp::SackProcessResult ack = sender.on_sack(peer_sack);
for (const sctp::DataChunk& chunk : ack.retransmissions) {
    send_network_order(sctp::encode_data_chunk(chunk));
}

// Timed-reliability sweep; emits at most one consolidated FORWARD-TSN.
sctp::ExpireResult expired = sender.expire(now_ms);
for (const sctp::ForwardTsnChunk& forward : expired.forward_tsns) {
    send_network_order(sctp::encode_forward_tsn(forward));
}
```

`FORWARD-TSN` stream entries contain only ordered streams with messages that
were actually abandoned, and only the newest skipped `SSN` per stream.
Unordered messages are never listed. A `new_cumulative_tsn` may lag a skipped
stream's TSNs when an earlier unacknowledged message must remain reliable;
the receiver still removes the skipped stream's partial fragments and
advances that stream's `next_ssn` without disturbing other streams.

## Receiver FORWARD-TSN Handling

```cpp
sctp::ForwardTsnChunk forward = /* decoded peer chunk */;
sctp::ReceiveResult result = receiver.receive_forward_tsn(forward);
for (sctp::Message& message : result.delivered) {
    deliver_to_application(message.stream_id, message.ppid,
                           std::move(message.payload));
}
```

Processing advances the cumulative TSN point, removes buffered TSNs and
partial fragments covered by the new cumulative point, discards partial
messages for every skipped ordered stream, advances those streams'
`next_ssn`, and immediately drains newly unblocked complete messages. All
removed payload is returned to the advertised receive window (`a_rwnd`).

## Files

- `include/sctp/sctp_core.hpp`: complete header-only implementation.
- `include/sctp.hpp`, `sctp_core.hpp`: convenience umbrella headers.
- `tests/test_sctp_core.cpp`: serial wrap, SACK encoding, reassembly,
  multi-stream ordering, FORWARD-TSN, fast retransmit and PR-SCTP tests.
