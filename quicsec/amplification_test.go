package quicsec

import (
	"errors"
	"net/netip"
	"sync"
	"testing"
)

func TestAmplificationThreeTimesHardLimit(t *testing.T) {
	l := NewLimiter()

	// With zero inbound bytes, no datagram may be emitted (no unprompted
	// amplification at all).
	if l.CanSend(1) {
		t.Fatal("send allowed before any inbound datagram")
	}
	if err := l.Reserve(1); !errors.Is(err, ErrAmplificationLimit) {
		t.Fatalf("zero-inbound reserve err = %v", err)
	}

	// 400 inbound bytes allow exactly 1200 outbound bytes.
	l.ObserveIncoming(400)
	in, out, _ := l.Stats()
	if in != 400 || out != 0 {
		t.Fatalf("stats = (%d,%d), want (400,0)", in, out)
	}

	if err := l.Reserve(1199); err != nil {
		t.Fatalf("reserve 1199: %v", err)
	}
	if !l.CanSend(1) {
		t.Fatal("final byte at the exact 3x boundary must still fit")
	}
	if err := l.Reserve(2); !errors.Is(err, ErrAmplificationLimit) {
		t.Fatalf("over-budget reserve err = %v", err)
	}
	// The rejected reservation must not have moved the counter.
	if _, out, _ := l.Stats(); out != 1199 {
		t.Fatalf("rejected reservation mutated counter: %d", out)
	}
	// Exact boundary: the 1200th byte is still permitted (3x, not 3x-1).
	if err := l.Reserve(1); err != nil {
		t.Fatalf("exact 3x boundary reserve: %v", err)
	}
	if err := l.Reserve(1); !errors.Is(err, ErrAmplificationLimit) {
		t.Fatalf("byte 1201 should be blocked: %v", err)
	}
}

func TestAmplificationCumulativeAndRecovery(t *testing.T) {
	l := NewLimiter()
	l.ObserveIncoming(100)
	if err := l.Reserve(300); err != nil {
		t.Fatal(err)
	}
	// Exhausted budget reopens after additional inbound traffic.
	if err := l.Reserve(1); !errors.Is(err, ErrAmplificationLimit) {
		t.Fatalf("exhausted limiter err = %v", err)
	}
	l.ObserveIncoming(100) // 200 inbound -> 600 budget, 300 used
	if err := l.Reserve(300); err != nil {
		t.Fatalf("refilled budget reserve: %v", err)
	}
	if err := l.Reserve(1); !errors.Is(err, ErrAmplificationLimit) {
		t.Fatalf("expected hard block again: %v", err)
	}

	// Validation removes the limit permanently.
	l.Validate()
	if !l.Validated() {
		t.Fatal("Validate did not take effect")
	}
	if err := l.Reserve(1_000_000); err != nil {
		t.Fatalf("validated peer blocked: %v", err)
	}
}

func TestLimiterConcurrentRace(t *testing.T) {
	l := NewLimiter()
	l.ObserveIncoming(100_000)

	var wg sync.WaitGroup
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := 0; i < 2000; i++ {
				l.ObserveIncoming(10)
				err := l.Reserve(30)
				if err != nil && !errors.Is(err, ErrAmplificationLimit) {
					t.Errorf("unexpected reserve error: %v", err)
					return
				}
				_ = l.CanSend(7)
			}
		}()
	}
	wg.Wait()

	// Invariant: while unvalidated, outbound never exceeds 3x inbound even
	// under concurrent reservations.
	in, out, validated := l.Stats()
	if validated || out > in*AmplificationLimit {
		t.Fatalf("invariant broken: in=%d out=%d validated=%v", in, out, validated)
	}
}

func TestRegistryConnectionCounts(t *testing.T) {
	r := NewRegistry()
	a := netip.MustParseAddr("192.0.2.1")
	b := netip.MustParseAddr("192.0.2.2")

	if n, err := r.AddConnection(a, 2); err != nil || n != 1 {
		t.Fatalf("first add: n=%d err=%v", n, err)
	}
	if n, err := r.AddConnection(a, 2); err != nil || n != 2 {
		t.Fatalf("second add: n=%d err=%v", n, err)
	}
	if _, err := r.AddConnection(a, 2); !errors.Is(err, ErrConnectionLimit) {
		t.Fatalf("limit err = %v", err)
	}
	if n, err := r.AddConnection(b, 2); err != nil || n != 1 {
		t.Fatalf("peer b add: n=%d err=%v", n, err)
	}
	if r.TotalConnections() != 3 {
		t.Fatalf("total = %d, want 3", r.TotalConnections())
	}
	if r.RemoveConnection(a) != 1 {
		t.Fatal("remove did not decrement")
	}
	if n, err := r.AddConnection(a, 2); err != nil || n != 2 {
		t.Fatalf("post-remove add: n=%d err=%v", n, err)
	}
	// Underflow guard.
	r.RemoveConnection(b)
	if got := r.RemoveConnection(b); got != 0 {
		t.Fatalf("underflow guard: %d", got)
	}
}

func TestRegistryConcurrentRace(t *testing.T) {
	r := NewRegistry()
	peers := []netip.Addr{
		netip.MustParseAddr("10.0.0.1"),
		netip.MustParseAddr("10.0.0.2"),
		netip.MustParseAddr("10.0.0.3"),
		netip.MustParseAddr("2001:db8::1"),
	}

	var wg sync.WaitGroup
	for g := 0; g < 12; g++ {
		wg.Add(1)
		go func(id int) {
			defer wg.Done()
			for i := 0; i < 500; i++ {
				peer := peers[(id+i)%len(peers)]
				l := r.LimiterFor(peer)
				l.ObserveIncoming(100)
				_ = l.Reserve(250)
				if _, err := r.AddConnection(peer, 0); err != nil {
					t.Errorf("AddConnection: %v", err)
					return
				}
				r.RemoveConnection(peer)
				_ = r.Connections(peer)
			}
		}(g)
	}
	wg.Wait()

	if r.Len() != len(peers) {
		t.Fatalf("registry len = %d, want %d", r.Len(), len(peers))
	}
	if r.TotalConnections() != 0 {
		t.Fatalf("connections not balanced: %d", r.TotalConnections())
	}
	for _, p := range peers {
		in, out, validated := r.LimiterFor(p).Stats()
		if validated || out > in*AmplificationLimit {
			t.Fatalf("limiter invariant for %v: in=%d out=%d", p, in, out)
		}
	}

	r.DeletePeer(peers[0])
	if r.Len() != len(peers)-1 {
		t.Fatal("DeletePeer did not remove state")
	}
}
