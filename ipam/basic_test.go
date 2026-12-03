package ipam

import (
	"errors"
	"fmt"
	"testing"
	"time"
)

func TestIPv4BasicAllocationAndReservation(t *testing.T) {
	now := time.Unix(1000, 0)
	a := newTestAllocator(t, ipv4Range(), &now)

	// /29 reserves .0 (network), .7 (broadcast) and .1 (gateway).
	// Allocatable: .2 .. .6 => five addresses.
	seen := map[string]bool{}
	for i := 0; i < 5; i++ {
		lease, err := a.Allocate(AllocateOptions{
			ContainerID: fmt.Sprintf("c%d", i),
			IfName:      "eth0",
			Family:      FamilyIPv4,
		})
		if err != nil {
			t.Fatalf("allocate %d: %v", i, err)
		}
		ip := lease.FirstIP()
		if ip.To4() == nil {
			t.Fatalf("expected IPv4, got %v", ip)
		}
		if seen[ip.String()] {
			t.Fatalf("duplicate allocation %s", ip)
		}
		seen[ip.String()] = true
	}
	for _, reserved := range []string{"10.0.0.0", "10.0.0.1", "10.0.0.7"} {
		if seen[reserved] {
			t.Fatalf("reserved address %s was allocated", reserved)
		}
	}
	if _, err := a.Allocate(AllocateOptions{
		ContainerID: "full",
		IfName:      "eth0",
		Family:      FamilyIPv4,
	}); !errors.Is(err, ErrNoIPAvailable) {
		t.Fatalf("want ErrNoIPAvailable, got %v", err)
	}

	ok, err := a.Release("c0", "eth0")
	if err != nil || !ok {
		t.Fatalf("release failed ok=%v err=%v", ok, err)
	}
	lease, err := a.Allocate(AllocateOptions{
		ContainerID: "replacement",
		IfName:      "eth0",
		Family:      FamilyIPv4,
	})
	if err != nil {
		t.Fatalf("reallocation after release: %v", err)
	}
	if !seen[lease.FirstIP().String()] {
		t.Fatalf("reallocated unknown IP %s", lease.FirstIP())
	}

	// Replaying a delete is a safe no-op.
	ok, err = a.Release("c0", "eth0")
	if err != nil || ok {
		t.Fatalf("idempotent delete expected false,nil got %v,%v", ok, err)
	}
}

func TestExcludeRangeBoundariesAndOverlap(t *testing.T) {
	cfg := Config{Ranges: []Range{{
		Subnet:   "192.168.0.0/24",
		Gateway:  "192.168.0.1",
		Excludes: []ExcludeRange{{CIDR: "192.168.0.8/29"}, {CIDR: "192.168.0.16/30"}},
	}}}
	now := time.Unix(0, 0)
	a := newTestAllocator(t, cfg, &now)

	blackhole := map[string]bool{}
	for i := 8; i <= 15; i++ {
		blackhole[fmt.Sprintf("192.168.0.%d", i)] = true
	}
	for _, i := range []int{16, 17, 18, 19} {
		blackhole[fmt.Sprintf("192.168.0.%d", i)] = true
	}

	stats := a.Stats()[0]
	usable := stats.Available
	// 256 total minus network, broadcast, gateway, 8-address and
	// 4-address excludes.
	wantAvailable := U128From64(256 - 2 - 1 - 8 - 4)
	if usable.Cmp(wantAvailable) != 0 {
		t.Fatalf("available = %s want %s", usable, wantAvailable)
	}

	seen := map[string]bool{}
	n := usable.Lo
	for i := uint64(0); i < n; i++ {
		lease, err := a.Allocate(AllocateOptions{
			ContainerID: fmt.Sprintf("c%d", i),
			IfName:      "eth0",
			Family:      FamilyIPv4,
		})
		if err != nil {
			t.Fatalf("alloc %d: %v", i, err)
		}
		s := lease.FirstIP().String()
		if blackhole[s] {
			t.Fatalf("allocated excluded address %s", s)
		}
		if s == "192.168.0.0" || s == "192.168.0.1" || s == "192.168.0.255" {
			t.Fatalf("allocated reserved address %s", s)
		}
		if seen[s] {
			t.Fatalf("duplicate %s", s)
		}
		seen[s] = true
	}
	if uint64(len(seen)) != n {
		t.Fatalf("allocated %d want %d unique addresses", len(seen), n)
	}

	// Adjacent excludes are legal; overlapping excludes are rejected.
	adjacent := Config{Ranges: []Range{{
		Subnet:   "10.1.0.0/24",
		Excludes: []ExcludeRange{{CIDR: "10.1.0.8/30"}, {CIDR: "10.1.0.12/30"}},
	}}}
	if _, err := New(adjacent); err != nil {
		t.Fatalf("adjacent excludes should be valid: %v", err)
	}
	overlap := Config{Ranges: []Range{{
		Subnet:   "10.1.0.0/24",
		Excludes: []ExcludeRange{{CIDR: "10.1.0.8/29"}, {CIDR: "10.1.0.10/32"}},
	}}}
	if _, err := New(overlap); err == nil {
		t.Fatal("overlapping excludes must be rejected")
	}
}
