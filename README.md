# VRRPv3 control-plane package

Standard-library-only Go implementation of VRRPv3 (RFC 9568) for IPv4 and IPv6
virtual gateways.  The package provides both the wire codec and the
Initialize/Backup/Master state machine.

## Wire codec

```go
src := net.ParseIP("2001:db8::1")
dst := net.ParseIP("ff02::12")

p, err := vrrp.NewAdvertisement(42, 150, 250*time.Millisecond,
    net.ParseIP("2001:db8::2"),
    net.ParseIP("2001:db8::3"),
)
raw, err := p.MarshalIPv6(src, dst)
decoded, err := vrrp.ParseIPv6(raw, src, dst)
```

- The 12-bit Maximum Advertisement Interval is stored in centiseconds.
- IPv4 checksums cover the VRRP message only.
- IPv6 checksums include the RFC 8200 pseudo-header (Next Header 112).
- Address lists are size checked and must contain a single address family.

## State machine

```go
cfg := vrrp.Config{
    VRID:                  42,
    Priority:              150,
    AdvertisementInterval: 250 * time.Millisecond,
    PreemptMode:           true,
    VirtualIPs:            []net.IP{net.ParseIP("192.0.2.10")},
    PrimaryIP:             net.ParseIP("192.0.2.2"),
}
inst, err := vrrp.NewInstance(cfg)
actions, err := inst.Start(time.Now())

// Feed each received advertisement with its IP source address and wall clock.
actions, err = inst.HandlePacket(packet, sourceIP, now)

// Drive timers from the control-plane event loop.
actions = inst.Tick(now)
```

Actions include `SendAdvertisement`, state transitions, and the packets to
transmit.  `ActionTransitionToMaster` is the signal to atomically install the
virtual addresses in the data plane and emit gratuitous ARP or unsolicited
Neighbor Advertisements.  `ActionTransitionToBackup` is the signal to remove
them.

Timer behavior follows RFC 9568 exactly, in whole centiseconds:

```text
Skew_Time            = ((256 - Priority) * Master_Adver_Interval) / 256
Master_Down_Interval = (3 * Master_Adver_Interval) + Skew_Time
```

`Master_Adver_Interval` is learned from the latest advertisement.  A
priority-zero advertisement arms the Backup timer with `Skew_Time` instead of
`Master_Down_Interval`, providing graceful retirement.

Other semantics:

- Priority 255 is the IP address owner: it starts as Master, always preempts
  regardless of `PreemptMode`, and accepts its virtual addresses even when
  `AcceptMode` is false.
- `AcceptMode` only controls data-plane acceptance for a non-owner Master; it
  never influences election.
- Equal priorities are broken by the higher primary IP address (the IPv4 source
  address or IPv6 link-local source address).
- `Cluster` dispatches by VRID, keeping independent virtual routers isolated.

## Tests

```sh
go test ./...
```

The suite covers IPv4/IPv6 round trips, the IPv6 pseudo-header checksum vector,
dual-Master tie-breaking, non-preemptive isolation, graceful priority-zero
takeover, and multi-VRID dispatch.
