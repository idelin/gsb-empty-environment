package ipam

import (
	"errors"
	"fmt"
	"sync"
	"testing"
	"time"
)

func TestStaticReservationAndAtomicConflict(t *testing.T) {
	now := time.Unix(0, 0)
	a := newTestAllocator(t, ipv4Range(), &now)

	lease, err := a.Allocate(AllocateOptions{
		ContainerID: "web",
		IfName:      "eth0",
		RequestedIP: mustIP(t, "10.0.0.5"),
	})
	if err != nil {
		t.Fatalf("static alloc: %v", err)
	}
	if lease.FirstIP().String() != "10.0.0.5" {
		t.Fatalf("static alloc returned %s", lease.FirstIP())
	}

	// Same container/interface replays the same static address without
	// consuming another bit.
	replay, err := a.Allocate(AllocateOptions{
		ContainerID: "web",
		IfName:      "eth0",
		RequestedIP: mustIP(t, "10.0.0.5"),
	})
	if err != nil || len(replay.IPs) != 1 {
		t.Fatalf("static replay: %v len=%d", err, len(replay.IPs))
	}

	// A different address on the same lease key conflicts.
	if _, err := a.Allocate(AllocateOptions{
		ContainerID: "web",
		IfName:      "eth0",
		RequestedIP: mustIP(t, "10.0.0.6"),
	}); !errors.Is(err, ErrLeaseConflict) {
		t.Fatalf("want ErrLeaseConflict, got %v", err)
	}

	// Different containers concurrently racing one held IP all lose with
	// ErrIPInUse; exactly one holder can ever exist.
	var wg sync.WaitGroup
	errs := make(chan error, 32)
	for i := 0; i < 32; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			_, err := a.Allocate(AllocateOptions{
				ContainerID: fmt.Sprintf("rival-%d", i),
				IfName:      "eth0",
				RequestedIP: mustIP(t, "10.0.0.5"),
			})
			errs <- err
		}(i)
	}
	wg.Wait()
	close(errs)
	for err := range errs {
		if !errors.Is(err, ErrIPInUse) {
			t.Fatalf("rival wants ErrIPInUse, got %v", err)
		}
	}

	for _, tc := range []struct {
		ip   string
		want error
	}{
		{"10.0.0.0", ErrIPReserved},
		{"10.0.0.1", ErrIPReserved},
		{"10.0.0.7", ErrIPReserved},
		{"10.0.0.200", ErrOutOfRange},
		{"192.0.2.1", ErrOutOfRange},
	} {
		_, err := a.Allocate(AllocateOptions{
			ContainerID: "bad",
			IfName:      "eth0",
			RequestedIP: mustIP(t, tc.ip),
		})
		if !errors.Is(err, tc.want) {
			t.Fatalf("%s want %v got %v", tc.ip, tc.want, err)
		}
	}
}

func TestIdempotentReplayAndDualStack(t *testing.T) {
	now := time.Unix(0, 0)
	cfg := Config{Ranges: []Range{
		{Subnet: "10.0.0.0/24", Gateway: "10.0.0.1"},
		{Subnet: "fd00:aaaa::/64"},
	}}
	a := newTestAllocator(t, cfg, &now)

	first, err := a.Allocate(AllocateOptions{
		ContainerID: "pod",
		IfName:      "eth0",
		Family:      FamilyIPv4,
	})
	if err != nil {
		t.Fatalf("v4 alloc: %v", err)
	}
	second, err := a.Allocate(AllocateOptions{
		ContainerID: "pod",
		IfName:      "eth0",
		Family:      FamilyIPv4,
	})
	if err != nil {
		t.Fatalf("replay: %v", err)
	}
	if !sameIP(first.FirstIP(), second.FirstIP()) || len(second.IPs) != 1 {
		t.Fatalf("replay changed lease: %+v vs %+v", first, second)
	}

	dual, err := a.Allocate(AllocateOptions{
		ContainerID: "pod",
		IfName:      "eth0",
		Family:      FamilyIPv6,
	})
	if err != nil {
		t.Fatalf("v6 extension: %v", err)
	}
	if dual.IPv4() == nil || dual.IPv6() == nil || len(dual.IPs) != 2 {
		t.Fatalf("dual stack lease wrong: %+v", dual)
	}

	// Different interface name under the same container is a separate lease.
	other, err := a.Allocate(AllocateOptions{
		ContainerID: "pod",
		IfName:      "eth1",
		Family:      FamilyIPv4,
	})
	if err != nil || sameIP(other.FirstIP(), first.FirstIP()) {
		t.Fatal("ifName must be part of the lease key")
	}

	stats := a.Stats()
	if stats[0].Used != 2 || stats[1].Used != 1 {
		t.Fatalf("usage = v4:%d v6:%d", stats[0].Used, stats[1].Used)
	}

	ok, err := a.Release("pod", "eth0")
	if err != nil || !ok {
		t.Fatalf("dual release: %v %v", ok, err)
	}
	stats = a.Stats()
	if stats[0].Used != 1 || stats[1].Used != 0 {
		t.Fatalf("usage after release = v4:%d v6:%d", stats[0].Used, stats[1].Used)
	}
}
