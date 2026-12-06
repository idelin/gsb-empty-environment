# HIPv2 control plane

`formal.local/w07-94af433d6d` is a pure Go, standard-library-only implementation
of the RFC 7401 HIPv2 control plane. The root package is named `hip`.

The package provides:

- Big-endian encoding and decoding of the fixed 40-byte HIPv2 header and
  the 8-byte-aligned parameter TLV list.
- Strict rejection of duplicate or non-ascending parameter types and
  non-zero parameter padding.
- ORCHIDv2 (RFC 7343) HIT derivation, ECDSA P-256 HOST_ID parsing, and
  proof that a HOST_ID public key is bound to the Sender HIT.
- SHA-256 RHASH puzzles, constant-work caps, stateless PUZZLE opaque
  tokens, R1_COUNTER replay checks, and consumed-solution tracking.
- P-256 ECDH, RFC 7401 KEYMAT expansion, HMAC-SHA-256 verification,
  HIP_MAC/HIP_MAC_2 coverage rules, and ECDSA HIP_SIGNATURE handling.
- I1/R1/I2/R2 and UPDATE state machines that reject out-of-order
  transitions, HIT impersonation, truncated messages, and replayed
  puzzle solutions or UPDATE sequence numbers.

## Wire format

```go
id, _ := hip.GenerateHostIdentity()
peer := hip.HIT{}

p := hip.NewPacket(hip.PacketI1, id.HIT, peer)
p.SetParameter(hip.ParamHITSuiteList, []byte{hip.HITSuiteECDSA_P256_SHA256})
wire, err := p.Marshal()
parsed, err := hip.ParsePacket(wire)
```

`Marshal` computes the packet-only checksum used by this self-contained
package. For an actual IP envelope, build the RFC 7401 IPv4 or IPv6
pseudo-header and use `MarshalWithPseudoHeader` /
`ParsePacketWithPseudoHeader`:

```go
prefix, _ := hip.IPv6PseudoHeader(sourceIP, destinationIP, len(wire))
wire, _ = p.MarshalWithPseudoHeader(prefix)
parsed, _ = hip.ParsePacketWithPseudoHeader(wire, prefix)
```

## Base exchange

```go
initiator, _ := hip.NewInitiator(hip.Config{
    PrivateKey: initiatorKey,
    PeerHIT:    &responderHIT,
})
responder, _ := hip.NewResponder(hip.Config{
    PrivateKey:        responderKey,
    PeerHIT:           &initiatorHIT,
    PuzzleDifficulty:  8,
})

i1, _ := initiator.Start()
r1, _ := responder.HandleI1(i1)
i2, _ := initiator.HandleR1(r1)
r2, _ := responder.HandleI2(i2)
_, _ = initiator.HandleR2(r2)
```

Both machines end in `hip.StateEstablished` and contain identical
`KeySet.Raw` KEYMAT. `responder.ConsumedPuzzleCount()` records the
solution that may no longer be replayed.

## UPDATE

After establishment, either role can create a HMAC- and ECDSA-protected
UPDATE with a monotonic 32-bit SEQ value:

```go
update, _ := initiator.CreateUpdate()
err := responder.HandleUpdate(update)
```

`HandleUpdate` verifies HMAC-SHA-256 in constant time, then verifies the
ECDSA signature, and only then advances the monotonic UPDATE_ID. Reusing
an old packet returns `hip.ErrUpdateReplay`.

## Testing

```sh
go test ./...
go test -race ./...
```
