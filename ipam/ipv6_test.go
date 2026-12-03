package ipam

import (
	"errors"
	"fmt"
	"net"
	"testing"
	"time"
)

func TestIPv6LargeSlash64AndMaskBoundaries(t *testing.T) {
	now := time.Unix(0, 0)
	cfg := Config{Ranges: []Range{{
		Subnet:   "2001:db8::/64",
		Gateway:  "2001:db8::1",
		Excludes: []ExcludeRange{{CIDR: "2001:db8::1000/120"}},
	}}}
	a := newTestAllocator(t, cfg, &now)

	expectedSize := U128From64(1).Lsh(64)
	stats := a.Stats()[0]
	if !stats.Size.Equals(expectedSize) {
		t.Fatalf("/64 size = %s want %s", stats.Size, expectedSize)
	}
	// One gateway plus a 256-address exclude window.
	if stats.Reserved.Cmp(U128From64(1+256)) != 0 {
		t.Fatalf("reserved = %s", stats.Reserved)
	}

	seen := map[string]bool{}
	_, blackhole, perr := net.ParseCIDR("2001:db8::1000/120")
	if perr != nil {
		t.Fatal(perr)
	}
	for i := 0; i < 5000; i++ {
		lease, err := a.Allocate(AllocateOptions{
			ContainerID: fmt.Sprintf("v6-%d", i),
			IfName:      "eth0",
			Family:      FamilyIPv6,
		})
		if err != nil {
			t.Fatalf("v6 alloc %d: %v", i, err)
		}
		ip := lease.FirstIP()
		if ip.To4() != nil || len(ip) != net.IPv6len {
			t.Fatalf("not a 16-byte IPv6 address: %v", ip)
		}
		if !a.ranges[0].sub.ipnet.Contains(ip) {
			t.Fatalf("%s outside subnet", ip)
		}
		if seen[ip.String()] {
			t.Fatalf("duplicate IPv6 %s", ip)
		}
		seen[ip.String()] = true

		// Addresses inside the /120 blackhole or equal to the gateway
		// must never appear.
		if blackhole.Contains(ip) || ip.String() == "2001:db8::1" {
			t.Fatalf("reserved IPv6 %s was allocated", ip)
		}
	}

	// Static request for a valid high offset near the end of the /64
	// exercises the full 128-bit offset path without dense storage.
	high := mustIP(t, "2001:db8::ffff:ffff:ffff:fffe")
	lease, err := a.Allocate(AllocateOptions{
		ContainerID: "high-static",
		IfName:      "eth0",
		RequestedIP: high,
	})
	if err != nil {
		t.Fatalf("high static alloc: %v", err)
	}
	if lease.FirstIP().String() != high.String() {
		t.Fatalf("high static mismatch %s", lease.FirstIP())
	}

	// First address of the subnet is allocatable for IPv6 (no broadcast
	// concept). It was already handed out dynamically above, so a static
	// request must report ErrIPInUse rather than a reservation error.
	if _, err := a.Allocate(AllocateOptions{
		ContainerID: "network-addr",
		IfName:      "eth0",
		RequestedIP: mustIP(t, "2001:db8::"),
	}); !errors.Is(err, ErrIPInUse) {
		t.Fatalf("pre-allocated IPv6 network address want ErrIPInUse, got %v", err)
	}

	// Foreign-family and outside-subnet addresses fail cleanly.
	if _, err := a.Allocate(AllocateOptions{
		ContainerID: "foreign",
		IfName:      "eth0",
		RequestedIP: mustIP(t, "2001:db9::1"),
	}); !errors.Is(err, ErrOutOfRange) {
		t.Fatalf("outside subnet want ErrOutOfRange, got %v", err)
	}
}

func TestOffsetMappingNoOverflow(t *testing.T) {
	sub, err := parseSubnet("2001:db8::/64")
	if err != nil {
		t.Fatalf("parse: %v", err)
	}
	last := mustIP(t, "2001:db8::ffff:ffff:ffff:ffff")
	offset, err := sub.offsetOf(last)
	if err != nil {
		t.Fatalf("last offset: %v", err)
	}
	if !offset.Equals(maxForBits(64)) {
		t.Fatalf("last offset = %s", offset)
	}
	roundTrip, err := sub.ipAt(offset)
	if err != nil || roundTrip.String() != last.String() {
		t.Fatalf("round trip %v %s", err, roundTrip)
	}
	if _, err := sub.ipAt(sub.size); !errors.Is(err, ErrOutOfRange) {
		t.Fatalf("offset at size must cross mask boundary, got %v", err)
	}

	if _, err := parseSubnet("::/0"); err == nil {
		t.Fatal("IPv6 /0 with 128-bit size must be rejected as overflow")
	}
	if _, err := parseSubnet("0.0.0.0/0"); err != nil {
		t.Fatalf("IPv4 /0 is representable in 128 bits: %v", err)
	}
}

func maxForBits(bits uint) Uint128 {
	v := U128From64(1).Lsh(bits)
	d, _ := v.Sub(U128From64(1))
	return d
}

func TestExpiryCleanup(t *testing.T) {
	now := time.Unix(100, 0)
	a := newTestAllocator(t, ipv4Range(), &now)

	if _, err := a.Allocate(AllocateOptions{
		ContainerID: "short",
		IfName:      "eth0",
		Family:      FamilyIPv4,
		TTL:         time.Minute,
	}); err != nil {
		t.Fatalf("short lease: %v", err)
	}
	if _, err := a.Allocate(AllocateOptions{
		ContainerID: "forever",
		IfName:      "eth0",
		Family:      FamilyIPv4,
	}); err != nil {
		t.Fatalf("permanent lease: %v", err)
	}

	if _, ok := a.Get("short", "eth0"); !ok {
		t.Fatal("short lease should exist before expiry")
	}
	now = now.Add(2 * time.Minute)
	if _, ok := a.Get("short", "eth0"); ok {
		t.Fatal("expired lease should be invisible to Get")
	}
	if removed := a.CleanExpired(); removed != 1 {
		t.Fatalf("CleanExpired removed %d want 1", removed)
	}
	stats := a.Stats()[0]
	if stats.Used != 1 {
		t.Fatalf("used after cleanup = %d want 1", stats.Used)
	}

	// A fresh request reuses the key after expiration without leaking bits.
	lease, err := a.Allocate(AllocateOptions{
		ContainerID: "short",
		IfName:      "eth0",
		Family:      FamilyIPv4,
	})
	if err != nil {
		t.Fatalf("reallocation after expiry: %v", err)
	}
	if lease.ExpiresAt != (time.Time{}) {
		t.Fatal("new lease without TTL must be permanent")
	}
	if a.Stats()[0].Used != 2 {
		t.Fatalf("used after reallocation = %d want 2", a.Stats()[0].Used)
	}
}
