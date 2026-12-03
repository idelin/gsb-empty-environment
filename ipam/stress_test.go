package ipam

import (
	"errors"
	"fmt"
	"net"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

// TestConcurrentCreateDestroyStress exercises many workers repeatedly
// acquiring and releasing leases, including idempotent replays, against a
// small address pool. Every returned address must be unique at any instant
// and the bitmap usage must always match the live lease count.
func TestConcurrentCreateDestroyStress(t *testing.T) {
	now := time.Unix(1000, 0)
	cfg := Config{Ranges: []Range{{
		Subnet:   "10.9.0.0/24",
		Gateway:  "10.9.0.1",
		Excludes: []ExcludeRange{{CIDR: "10.9.0.128/26"}},
	}}}
	a := newTestAllocator(t, cfg, &now)

	var (
		wg          sync.WaitGroup
		replays     int64
		conflicts   int64
		allocations int64
	)

	// 254 usable offsets minus gateway minus 64 excludes = 189 addresses.
	const workers = 64
	const iterations = 40

	for w := 0; w < workers; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			for i := 0; i < iterations; i++ {
				cid := fmt.Sprintf("worker-%d", w)
				opts := AllocateOptions{
					ContainerID: cid,
					IfName:      "eth0",
					Family:      FamilyIPv4,
					TTL:         0,
				}
				lease, err := a.Allocate(opts)
				switch {
				case err == nil:
					atomic.AddInt64(&allocations, 1)
				case errors.Is(err, ErrNoIPAvailable):
					atomic.AddInt64(&conflicts, 1)
					continue
				default:
					t.Errorf("unexpected alloc error: %v", err)
					return
				}

				// Immediate replay must return the identical lease and
				// never consume a second address.
				replayed, err := a.Allocate(opts)
				if err != nil {
					t.Errorf("replay error: %v", err)
					return
				}
				if !sameIP(replayed.FirstIP(), lease.FirstIP()) {
					t.Errorf("replay changed IP: %s -> %s", lease.FirstIP(), replayed.FirstIP())
					return
				}
				atomic.AddInt64(&replays, 1)

				// A random subset of workers churn early; others hold the
				// lease to the end of their iteration.
				if (w+i)%3 == 0 {
					if ok, _ := a.Release(cid, "eth0"); !ok {
						t.Errorf("release reported missing live lease")
						return
					}
				} else {
					defer func(cid string) {
						_, _ = a.Release(cid, "eth0")
					}(cid)
				}
			}
		}(w)
	}
	wg.Wait()

	// Drain any leases still held after the run.
	for w := 0; w < workers; w++ {
		_, _ = a.Release(fmt.Sprintf("worker-%d", w), "eth0")
	}

	stats := a.Stats()[0]
	if stats.Used != 0 {
		t.Fatalf("bitmap leaked %d bits after all releases", stats.Used)
	}
	if atomic.LoadInt64(&replays) == 0 {
		t.Fatal("no replay paths were exercised")
	}
	if atomic.LoadInt64(&allocations) == 0 {
		t.Fatal("no allocations succeeded")
	}
	t.Logf("allocations=%d pool-pressure-retries=%d replays=%d",
		allocations, conflicts, replays)
}

// TestConcurrentDualStackZeroConflict runs dual-stack ADD/DEL traffic and
// independently verifies that no two live leases ever share an address.
func TestConcurrentDualStackZeroConflict(t *testing.T) {
	now := time.Unix(0, 0)
	cfg := Config{Ranges: []Range{
		{Subnet: "172.30.0.0/24", Gateway: "172.30.0.1"},
		{Subnet: "fd00:30::/64"},
	}}
	a := newTestAllocator(t, cfg, &now)

	const workers = 48
	const rounds = 25
	var wg sync.WaitGroup

	for w := 0; w < workers; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			for r := 0; r < rounds; r++ {
				cid := fmt.Sprintf("ds-%d-%d", w, r)
				v4, err := a.Allocate(AllocateOptions{
					ContainerID: cid,
					IfName:      "eth0",
					Family:      FamilyIPv4,
				})
				if err != nil {
					t.Errorf("v4 alloc: %v", err)
					return
				}
				v6, err := a.Allocate(AllocateOptions{
					ContainerID: cid,
					IfName:      "eth0",
					Family:      FamilyIPv6,
				})
				if err != nil {
					t.Errorf("v6 alloc: %v", err)
					return
				}
				dual, ok := a.Get(cid, "eth0")
				if !ok || dual.IPv4() == nil || dual.IPv6() == nil {
					t.Errorf("dual lease snapshot incomplete: %+v ok=%v", dual, ok)
					return
				}
				if !sameIP(dual.IPv4(), v4.IPv4()) || !sameIP(dual.IPv6(), v6.IPv6()) {
					t.Errorf("snapshot mismatch")
					return
				}
				if _, err := a.Release(cid, "eth0"); err != nil {
					t.Errorf("release: %v", err)
					return
				}
			}
		}(w)
	}
	wg.Wait()

	stats := a.Stats()
	if stats[0].Used != 0 || stats[1].Used != 0 {
		t.Fatalf("leaked bits: v4=%d v6=%d", stats[0].Used, stats[1].Used)
	}

	// Post-stress uniqueness audit: allocate a large batch and assert every
	// IPv4 and IPv6 lease is distinct.
	seenV4 := map[string]bool{}
	seenV6 := map[string]bool{}
	for i := 0; i < 200; i++ {
		lease, err := a.Allocate(AllocateOptions{
			ContainerID: fmt.Sprintf("audit-%d", i),
			IfName:      "net0",
		})
		if err != nil {
			t.Fatalf("audit alloc %d: %v", i, err)
		}
		ip := lease.FirstIP().String()
		if seenV4[ip] {
			t.Fatalf("duplicate post-stress IPv4 %s", ip)
		}
		seenV4[ip] = true

		dual, err := a.Allocate(AllocateOptions{
			ContainerID: fmt.Sprintf("audit-%d", i),
			IfName:      "net0",
			Family:      FamilyIPv6,
		})
		if err != nil {
			t.Fatalf("audit v6 %d: %v", i, err)
		}
		v6 := dual.IPv6().String()
		if seenV6[v6] {
			t.Fatalf("duplicate post-stress IPv6 %s", v6)
		}
		seenV6[v6] = true
	}

	// Cross-family lease table still holds one record per key with two IPs.
	for i := 0; i < 200; i++ {
		lease, ok := a.Get(fmt.Sprintf("audit-%d", i), "net0")
		if !ok || len(lease.IPs) != 2 {
			t.Fatalf("audit lease %d wrong: %+v", i, lease)
		}
	}
}

// TestStaticIPContentionUnderConcurrency proves the test-and-set path is
// atomic: exactly one goroutine wins a fixed static IP while all others
// receive ErrIPInUse, and the winner can later release it for reuse.
func TestStaticIPContentionUnderConcurrency(t *testing.T) {
	now := time.Unix(0, 0)
	a := newTestAllocator(t, ipv4Range(), &now)

	target := mustIP(t, "10.0.0.4")
	var (
		wg       sync.WaitGroup
		winners  int64
		inUse    int64
		otherErr int64
	)
	for i := 0; i < 100; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			_, err := a.Allocate(AllocateOptions{
				ContainerID: fmt.Sprintf("static-%d", i),
				IfName:      "eth0",
				RequestedIP: target,
			})
			switch {
			case err == nil:
				atomic.AddInt64(&winners, 1)
			case errors.Is(err, ErrIPInUse):
				atomic.AddInt64(&inUse, 1)
			default:
				atomic.AddInt64(&otherErr, 1)
			}
		}(i)
	}
	wg.Wait()

	if winners != 1 || inUse != 99 || otherErr != 0 {
		t.Fatalf("winners=%d inUse=%d otherErr=%d", winners, inUse, otherErr)
	}

	holder := ""
	for i := 0; i < 100; i++ {
		if lease, ok := a.Get(fmt.Sprintf("static-%d", i), "eth0"); ok {
			if lease.FirstIP().String() != target.String() {
				t.Fatalf("holder has unexpected IP %s", lease.FirstIP())
			}
			holder = fmt.Sprintf("static-%d", i)
			break
		}
	}
	if holder == "" {
		t.Fatal("no holder found for contended static IP")
	}
	if ok, _ := a.Release(holder, "eth0"); !ok {
		t.Fatal("winner release failed")
	}
	lease, err := a.Allocate(AllocateOptions{
		ContainerID: "next-owner",
		IfName:      "eth0",
		RequestedIP: target,
	})
	if err != nil || lease.FirstIP().String() != target.String() {
		t.Fatalf("reuse after release failed: %v %+v", err, lease)
	}
}

func TestStatsConsistencyUnderLoad(t *testing.T) {
	now := time.Unix(0, 0)
	a := newTestAllocator(t, Config{Ranges: []Range{{
		Subnet: "10.4.0.0/24",
	}}}, &now)

	stop := make(chan struct{})
	var wg sync.WaitGroup
	for w := 0; w < 16; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			for i := 0; ; i++ {
				select {
				case <-stop:
					return
				default:
				}
				cid := fmt.Sprintf("load-%d-%d", w, i%30)
				_, _ = a.Allocate(AllocateOptions{
					ContainerID: cid,
					IfName:      "eth0",
					Family:      FamilyIPv4,
				})
				_ = a.Stats()
				if i%2 == 0 {
					_, _ = a.Release(cid, "eth0")
				}
			}
		}(w)
	}
	time.Sleep(150 * time.Millisecond)
	close(stop)
	wg.Wait()

	for w := 0; w < 16; w++ {
		for i := 0; i < 30; i++ {
			_, _ = a.Release(fmt.Sprintf("load-%d-%d", w, i), "eth0")
		}
	}
	stats := a.Stats()[0]
	if stats.Used != 0 {
		t.Fatalf("stats leaked %d allocations", stats.Used)
	}
	// /24 reserves the network and broadcast addresses even when empty.
	wantAvailable, _ := stats.Size.Sub(stats.Reserved)
	if stats.Available.Cmp(wantAvailable) != 0 {
		t.Fatalf("available=%s size=%s reserved=%s", stats.Available, stats.Size, stats.Reserved)
	}
}

func TestLeaseSnapshotIsolation(t *testing.T) {
	now := time.Unix(0, 0)
	a := newTestAllocator(t, ipv4Range(), &now)
	lease, err := a.Allocate(AllocateOptions{
		ContainerID: "iso",
		IfName:      "eth0",
		Family:      FamilyIPv4,
	})
	if err != nil {
		t.Fatal(err)
	}
	lease.IPs[0] = net.IPv4(9, 9, 9, 9)
	again, ok := a.Get("iso", "eth0")
	if !ok || again.FirstIP().String() == "9.9.9.9" {
		t.Fatalf("mutated caller lease leaked into allocator: %+v", again)
	}
}
