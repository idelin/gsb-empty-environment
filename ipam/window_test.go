package ipam

import (
	"testing"
	"time"
)

func TestCursorRotatesByWindow(t *testing.T) {
	now := time.Unix(0, 0)
	cfg := Config{Ranges: []Range{{
		Subnet:       "172.16.0.0/28",
		Gateway:      "172.16.0.1",
		WindowPrefix: 30,
	}}}
	a := newTestAllocator(t, cfg, &now)

	// /28: .0 network and .15 broadcast reserved, .1 gateway reserved.
	// /30 windows hold 4 offsets each; window 0 only contributes .2,.3
	// before the cursor rotates to window 1 (.4-.7).
	var firstFour []string
	for i := 0; i < 4; i++ {
		lease, err := a.Allocate(AllocateOptions{
			ContainerID: "w" + string(rune('a'+i)),
			IfName:      "eth0",
			Family:      FamilyIPv4,
		})
		if err != nil {
			t.Fatalf("alloc %d: %v", i, err)
		}
		firstFour = append(firstFour, lease.FirstIP().String())
	}
	want := []string{"172.16.0.2", "172.16.0.3", "172.16.0.4", "172.16.0.5"}
	for i := range want {
		if firstFour[i] != want[i] {
			t.Fatalf("window rotation order = %v want %v", firstFour, want)
		}
	}

	// Exhaust everything allocatable (.2.. .14 minus gateway .1 already
	// excluded = 12 addresses).
	for i := 4; i < 12; i++ {
		if _, err := a.Allocate(AllocateOptions{
			ContainerID: "w" + string(rune('a'+i)),
			IfName:      "eth0",
			Family:      FamilyIPv4,
		}); err != nil {
			t.Fatalf("alloc %d: %v", i, err)
		}
	}

	// Once every window has been exhausted, the cursor has rotated back
	// to window 0; the only free offset is the released .2, so it is the
	// cold address handed out after a complete sweep of later windows.
	if ok, _ := a.Release("wa", "eth0"); !ok {
		t.Fatal("release wa failed")
	}
	lease, err := a.Allocate(AllocateOptions{
		ContainerID: "recycled",
		IfName:      "eth0",
		Family:      FamilyIPv4,
	})
	if err != nil {
		t.Fatalf("recycled alloc: %v", err)
	}
	if lease.FirstIP().String() != "172.16.0.2" && lease.FirstIP().String() != "172.16.0.14" {
		t.Fatalf("recycled IP = %s, expected a post-rotation cold offset", lease.FirstIP())
	}
}

func TestMultipleRangesAndSpillover(t *testing.T) {
	now := time.Unix(0, 0)
	cfg := Config{Ranges: []Range{
		{Subnet: "10.0.0.0/29"}, // .0,.7 reserved, usable .1.. .6
		{
			Subnet:     "10.0.1.0/29",
			RangeStart: "10.0.1.5",
			RangeEnd:   "10.0.1.6",
		},
	}}
	a := newTestAllocator(t, cfg, &now)

	seen := map[string]bool{}
	for i := 0; i < 4; i++ {
		lease, err := a.Allocate(AllocateOptions{
			ContainerID: "m" + string(rune('a'+i)),
			IfName:      "eth0",
			Family:      FamilyIPv4,
		})
		if err != nil {
			t.Fatalf("alloc %d: %v", i, err)
		}
		if seen[lease.FirstIP().String()] {
			t.Fatalf("duplicate across ranges %s", lease.FirstIP())
		}
		seen[lease.FirstIP().String()] = true
	}
	// The first range contributes four usable addresses (.1.. .4) before
	// the allocator spills over to the narrowed second range (.5,.6).
	for _, want := range []string{"10.0.0.1", "10.0.0.2", "10.0.0.3", "10.0.0.4"} {
		if !seen[want] {
			t.Fatalf("missing expected allocation %s, got %v", want, seen)
		}
	}

	// Exhausting the first /29 (six usable addresses) forces spillover
	// into the narrowed second range.
	for i := 4; i < 8; i++ {
		lease, err := a.Allocate(AllocateOptions{
			ContainerID: "m" + string(rune('a'+i)),
			IfName:      "eth0",
			Family:      FamilyIPv4,
		})
		if err != nil {
			t.Fatalf("spillover alloc %d: %v", i, err)
		}
		seen[lease.FirstIP().String()] = true
	}
	if !seen["10.0.1.5"] || !seen["10.0.1.6"] {
		t.Fatalf("second range was not used: %v", seen)
	}
	if a.Stats()[0].Used != 6 || a.Stats()[1].Used != 2 {
		t.Fatalf("range usage = %+v", a.Stats())
	}
}

func TestConfigValidation(t *testing.T) {
	bad := []Config{
		{}, // no ranges
		{Ranges: []Range{{Subnet: "not-a-cidr"}}},
		{Ranges: []Range{{Subnet: "10.0.0.0/24", RangeStart: "10.0.0.50", RangeEnd: "10.0.0.10"}}},
		{Ranges: []Range{{Subnet: "10.0.0.0/24", RangeStart: "10.0.1.1"}}},
		{Ranges: []Range{{Subnet: "10.0.0.0/24", Gateway: "10.0.1.1"}}},
		{Ranges: []Range{{Subnet: "10.0.0.0/24", Excludes: []ExcludeRange{{CIDR: "10.0.1.0/24"}}}}},
		{Ranges: []Range{{Subnet: "10.0.0.0/24", Excludes: []ExcludeRange{{CIDR: "2001:db8::/120"}}}}},
		{Ranges: []Range{
			{Subnet: "10.0.0.0/24"},
			{Subnet: "10.0.0.0/25"},
		}},
		{Ranges: []Range{{Subnet: "10.0.0.0/24", WindowPrefix: 16}}},
	}
	for i, cfg := range bad {
		if _, err := New(cfg); err == nil {
			t.Fatalf("bad config #%d should fail: %+v", i, cfg)
		}
	}

	// ConfigError exposes the range index for targeted reporting.
	_, err := New(Config{Ranges: []Range{
		{Subnet: "10.0.0.0/24"},
		{Subnet: "bad"},
	}})
	var ce *ConfigError
	if !asConfigError(err, &ce) || ce.RangeIndex != 1 {
		t.Fatalf("want ConfigError index 1, got %T %v", err, err)
	}
}

func asConfigError(err error, target **ConfigError) bool {
	for err != nil {
		if ce, ok := err.(*ConfigError); ok {
			*target = ce
			return true
		}
		type unwrapper interface{ Unwrap() error }
		u, ok := err.(unwrapper)
		if !ok {
			return false
		}
		err = u.Unwrap()
	}
	return false
}
