package ipam

import (
	"errors"
	"testing"
	"time"
)

func TestWindowIntraWrapAndColdReuse(t *testing.T) {
	now := time.Unix(0, 0)
	// /24 with a /26 rotation window (64 offsets). Network and broadcast
	// are reserved, leaving .1.. .254.
	cfg := Config{Ranges: []Range{{
		Subnet:       "10.20.0.0/24",
		WindowPrefix: 26,
	}}}
	a := newTestAllocator(t, cfg, &now)

	// Fill the first window's usable addresses (.1 .. .63).
	for i := 1; i <= 63; i++ {
		if _, err := a.Allocate(AllocateOptions{
			ContainerID: "fill-" + itoa(i),
			IfName:      "eth0",
			Family:      FamilyIPv4,
		}); err != nil {
			t.Fatalf("fill %d: %v", i, err)
		}
	}

	// Cursor must now be inside window 1, not back at the released offset.
	r := a.ranges[0]
	if !r.windowIdx.Equals(U128From64(1)) {
		t.Fatalf("window index = %s want 1", r.windowIdx)
	}

	// Release an early address inside the already-rotated-away window 0.
	if ok, _ := a.Release("fill-10", "eth0"); !ok {
		t.Fatal("release fill-10 failed")
	}

	// Allocate twice inside window 1; the released window-0 address must
	// not be reused while window 1 still has free capacity.
	first, err := a.Allocate(AllocateOptions{
		ContainerID: "cold-1",
		IfName:      "eth0",
		Family:      FamilyIPv4,
	})
	if err != nil {
		t.Fatalf("cold-1: %v", err)
	}
	if first.FirstIP().String() == "10.20.0.10" {
		t.Fatal("freshly released window-0 address was reused too early")
	}

	// Exhaust every remaining address except the released .10. There are
	// 254 usable addresses total; 64 are held at this point (62 from the
	// first fill plus two window-1 allocations), so 190 more consume the
	// pool down to the single cold address .10.
	for i := 0; i < 190; i++ {
		lease, err := a.Allocate(AllocateOptions{
			ContainerID: "drain-" + itoa(i),
			IfName:      "eth0",
			Family:      FamilyIPv4,
		})
		if err != nil {
			t.Fatalf("drain %d: %v", i, err)
		}
		_ = lease
	}

	last, err := a.Allocate(AllocateOptions{
		ContainerID: "final-reuse",
		IfName:      "eth0",
		Family:      FamilyIPv4,
	})
	if err != nil {
		t.Fatalf("final reuse: %v", err)
	}
	if last.FirstIP().String() != "10.20.0.10" {
		t.Fatalf("expected cold reuse of 10.20.0.10 after rotation, got %s", last.FirstIP())
	}

	// With every usable address now held, the next request must fail.
	if _, err := a.Allocate(AllocateOptions{
		ContainerID: "overflow",
		IfName:      "eth0",
		Family:      FamilyIPv4,
	}); !errors.Is(err, ErrNoIPAvailable) {
		t.Fatalf("want ErrNoIPAvailable after full pool, got %v", err)
	}
}
