# `rtp` — RTP/RTCP codecs, RFC 3550 statistics and NACK state machine

A standard-library-only Go package for embeddable real-time media servers
(SFU / recording / gateway). Module path:
`prescreen.local/ps-5e174f9383/rtp`.

## What is inside

- `rtp.go` — strict RFC 3550 RTP fixed header, CSRC list and padding
  (`UnmarshalPacket` / `Packet.Marshal`).
- `extension.go` — RFC 8285 one-byte (`0xBEDE`) and two-byte (`0x1000`)
  header extension element codecs, including reserved-ID and truncation
  rejection.
- `rtcp.go` — RTCP common header and compound packets: `SenderReport`
  (SR/200), `ReceiverReport` (RR/201), `SourceDescription` (SDES/202),
  `Bye` (203), plus raw retention of unknown types. `ParseCompound` parses
  a concatenated compound packet; `CompoundPacket.Marshal` builds one.
- `nack.go` — RFC 4585 RTPFB (PT=205, FMT=1) Generic NACK: `GenericNack`,
  `NackEntry{PID, BLP}`, PID/BLP bitmap pack/unpack and
  `GroupNackEntries` (17 packets per entry, wrap-safe in extended space).
- `stats.go` — 24-bit signed two's-complement loss field with saturation
  (`EncodeSigned24`/`DecodeSigned24`, range `[-8388608, 8388607]`) and the
  RFC 3550 A.8 interarrival jitter EWMA (`JitterEstimator`).
- `seq.go` — faithful RFC 3550 Appendix A.1 state machine `SeqState`
  (`BaseSeq/MaxSeq/Cycles/BadSeq/Probation`, `MAX_DROPOUT=3000`,
  `MAX_MISORDER=100`, `MIN_SEQUENTIAL=2`), A.3 interval fraction/cumulative
  loss and `ReportBlock` construction.
- `jitterbuffer.go` — bounded (`Capacity`), thread-safe reordering jitter
  buffer with A.8-driven adaptive playout delay and hole-timeout watermark
  advance.
- `nackgen.go` — `NackGenerator`: tracks missing extended sequences/ranges,
  packs compact PID/BLP entries, throttles resends by `ResendInterval`
  (default RTT) and `MaxRetries`, and clears pending entries on
  `OnPacketReceived` (late retransmit) or `SetPlayoutWatermark`.

## Quick example

```go
import "prescreen.local/ps-5e174f9383/rtp"

// Receive an RTP packet.
pkt, err := rtp.UnmarshalPacket(udpPayload)
if err != nil {
    return err
}

// Per-SSRC sequence + statistics state.
st := rtp.NewSeqState(pkt.SequenceNumber)
st.Process(pkt.SequenceNumber, pkt.Timestamp, arrivalInClockUnits)
rb := st.ReportBlock(ssrc, lsr, dlsr) // fraction_lost + 24-bit cumulative + J

// Track losses and emit throttled Generic NACKs.
nackGen := rtp.NewNackGenerator(rtp.NackGeneratorConfig{
    MaxRetries:     5,
    RTT:            20 * time.Millisecond,
    ResendInterval: 20 * time.Millisecond,
})
nackGen.AddMissing(extendedMissingSeqs...)
if nack := nackGen.GenerateNACK(nowMs, senderSSRC, mediaSSRC); nack != nil {
    wire, _ := nack.Marshal() // RTCP RTPFB Generic NACK bytes
    _ = sendRTCP(wire)
}
// On a (re)transmitted packet:
nackGen.OnPacketReceived(extendedSeq)
// When the playout watermark advances:
nackGen.SetPlayoutWatermark(jitterBuffer.Watermark())

// Parse incoming compound RTCP.
compound, err := rtp.ParseCompound(rtcpBytes)
for _, msg := range compound.Packets {
    switch m := msg.(type) {
    case *rtp.GenericNack:
        for _, e := range m.Entries {
            missing := e.Sequences() // PID + BLP-decoded sequence numbers
            _ = missing
        }
    case *rtp.ReceiverReport:
        for _, rb := range m.Reports {
            _ = rb.FractionLost
            _ = rb.CumulativeLost // signed 24-bit decoded
            _ = rb.Jitter
        }
    }
}
```

## Tests

```sh
go test ./...
go test -race ./...
```

The suite covers the required scenarios: out-of-order `65535 -> 0` wrap,
negative 24-bit cumulative loss encoding (including saturation), FCI
PID/BLP pack/unpack (17-packet bursts and wrap), and burst-loss NACK
throttling, retry limits, repair/watermark convergence.
