package wlb

import (
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

type fakeClock struct{ nano atomic.Int64 }

func (f *fakeClock) now() time.Time          { return time.Unix(0, f.nano.Load()) }
func (f *fakeClock) advance(d time.Duration) { f.nano.Add(int64(d)) }

func newTestBalancer(clk *fakeClock, cfg Config) *Balancer {
	cfg.Now = clk.now
	return NewBalancer(cfg)
}

// pickN performs n picks without releasing, returning per-host pick counts
// and the release functions (so callers can drain between buckets).
func pickN(b *Balancer, n int) (map[*Host]int, []func()) {
	counts := map[*Host]int{}
	dones := make([]func(), 0, n)
	for i := 0; i < n; i++ {
		h, done := b.Pick()
		if h == nil {
			continue
		}
		counts[h]++
		dones = append(dones, done)
	}
	return counts, dones
}

func releaseAll(dones []func()) {
	for _, d := range dones {
		d()
	}
}

func TestSlowStartRampDistribution(t *testing.T) {
	clk := &fakeClock{}
	b := newTestBalancer(clk, Config{
		SlowStart: SlowStartConfig{Window: 100 * time.Second, Aggression: 1, MinWeightPercent: 10},
	})
	warm := NewHost("warm", 0, 100)
	cold := NewHost("cold", 0, 100)
	b.AddHost(warm)
	b.AddHost(cold)

	b.MarkHealthy(warm)
	clk.advance(200 * time.Second) // warm host graduates long ago
	b.MarkHealthy(cold)            // cold host starts its window now

	const picks = 11000
	shareOf := func(h *Host) float64 {
		counts, dones := pickN(b, picks)
		defer releaseAll(dones)
		return float64(counts[h]) / picks
	}

	// elapsed=10s -> effective weight 100*0.1=10 -> expected share 10/110 ~= 9.1%
	clk.advance(10 * time.Second)
	s1 := shareOf(cold)
	if s1 < 0.06 || s1 > 0.13 {
		t.Fatalf("early ramp share = %.3f, want ~0.091", s1)
	}

	// elapsed=50s -> effective weight 50 -> expected share 50/150 ~= 33.3%
	clk.advance(40 * time.Second)
	s2 := shareOf(cold)
	if s2 < 0.29 || s2 > 0.38 {
		t.Fatalf("mid ramp share = %.3f, want ~0.333", s2)
	}

	// elapsed=100s -> window over, full weight -> expected share 50%
	clk.advance(50 * time.Second)
	s3 := shareOf(cold)
	if s3 < 0.45 || s3 > 0.55 {
		t.Fatalf("post-window share = %.3f, want ~0.5", s3)
	}

	if !(s1 < s2 && s2 < s3) {
		t.Fatalf("shares not monotonically increasing: %.3f %.3f %.3f", s1, s2, s3)
	}
	if cold.State() != StateActive {
		t.Fatalf("cold host state = %v, want active after window", cold.State())
	}
}

func TestSlowStartEffectiveWeightCurve(t *testing.T) {
	clk := &fakeClock{}
	b := newTestBalancer(clk, Config{
		SlowStart: SlowStartConfig{Window: 100 * time.Second, Aggression: 2, MinWeightPercent: 10},
	})
	h := NewHost("h", 0, 200)
	b.AddHost(h)
	b.MarkHealthy(h)

	if got := h.EffectiveWeight(); got != 20 { // floor: 10% of 200
		t.Fatalf("effective weight at t=0 = %v, want 20 (min floor)", got)
	}
	clk.advance(25 * time.Second)
	// (25/100)^(1/2) = 0.5 -> 100
	if got := h.EffectiveWeight(); got != 100 {
		t.Fatalf("effective weight at t=25 = %v, want 100", got)
	}
	clk.advance(75 * time.Second)
	if got := h.EffectiveWeight(); got != 200 {
		t.Fatalf("effective weight after window = %v, want 200", got)
	}
	if h.State() != StateActive {
		t.Fatalf("state = %v, want active", h.State())
	}
}

func TestSlowStartResetOnReconnect(t *testing.T) {
	clk := &fakeClock{}
	b := newTestBalancer(clk, Config{
		SlowStart: SlowStartConfig{Window: 100 * time.Second, Aggression: 1, MinWeightPercent: 10},
	})
	h := NewHost("h", 0, 100)
	b.AddHost(h)
	b.MarkHealthy(h)
	clk.advance(200 * time.Second)
	if got := h.EffectiveWeight(); got != 100 {
		t.Fatalf("effective weight = %v, want 100", got)
	}

	// Health flap: recovery restarts the window from the floor.
	b.MarkUnhealthy(h)
	clk.advance(10 * time.Second)
	b.MarkHealthy(h)
	if h.State() != StateWarming {
		t.Fatalf("state after re-health = %v, want warming", h.State())
	}
	if got := h.EffectiveWeight(); got != 10 {
		t.Fatalf("effective weight after recovery = %v, want 10 (floor)", got)
	}

	// Explicit reconnect reset on an active host re-enters the window.
	clk.advance(200 * time.Second)
	if got := h.EffectiveWeight(); got != 100 {
		t.Fatalf("effective weight = %v, want 100", got)
	}
	h.ResetSlowStart()
	if h.State() != StateWarming {
		t.Fatalf("state after ResetSlowStart = %v, want warming", h.State())
	}
	if got := h.EffectiveWeight(); got != 10 {
		t.Fatalf("effective weight after ResetSlowStart = %v, want 10", got)
	}
}

func TestPanicModeAdmitsUnhealthyHosts(t *testing.T) {
	clk := &fakeClock{}
	b := newTestBalancer(clk, Config{PanicThreshold: 50})
	hosts := make([]*Host, 4)
	for i := range hosts {
		hosts[i] = NewHost(string(rune('a'+i)), 0, 100)
		b.AddHost(hosts[i])
	}
	b.MarkHealthy(hosts[0]) // 25% healthy < 50% -> panic

	if !b.InPanic(0) {
		t.Fatal("expected panic mode at 25% healthy")
	}
	counts, dones := pickN(b, 40000)
	releaseAll(dones)
	for _, h := range hosts {
		share := float64(counts[h]) / 40000
		if share < 0.20 || share > 0.30 {
			t.Fatalf("host %s share = %.3f, want ~0.25 in panic mode", h.Addr(), share)
		}
	}

	// Recover to 75% healthy: panic lifts, unhealthy host is filtered out.
	b.MarkHealthy(hosts[1])
	b.MarkHealthy(hosts[2])
	if b.InPanic(0) {
		t.Fatal("expected panic mode to lift at 75% healthy")
	}
	counts, dones = pickN(b, 10000)
	releaseAll(dones)
	if counts[hosts[3]] != 0 {
		t.Fatalf("unhealthy host received %d picks outside panic mode", counts[hosts[3]])
	}
}

func TestPrioritySpillover(t *testing.T) {
	clk := &fakeClock{}
	b := newTestBalancer(clk, Config{
		PanicThreshold:         1, // effectively disabled
		OverprovisioningFactor: 1.4,
	})
	// P0: 2 of 4 healthy (50%) -> availability 50*1.4 = 70
	for i := 0; i < 4; i++ {
		h := NewHost("p0-"+string(rune('a'+i)), 0, 100)
		b.AddHost(h)
		if i < 2 {
			b.MarkHealthy(h)
		}
	}
	// P1: 2 of 2 healthy -> availability min(100*1.4, 100) = 100
	p1 := make([]*Host, 2)
	for i := range p1 {
		p1[i] = NewHost("p1-"+string(rune('a'+i)), 1, 100)
		b.AddHost(p1[i])
		b.MarkHealthy(p1[i])
	}

	const picks = 100000
	p0Count := 0
	for i := 0; i < picks; i++ {
		h, done := b.Pick()
		if h == nil {
			t.Fatal("Pick returned nil host")
		}
		if h.Priority() == 0 {
			p0Count++
		}
		done()
	}
	// Normalized shares: P0 = 70/170 ~= 41.2%, P1 = 100/170 ~= 58.8%.
	share := float64(p0Count) / picks
	if share < 0.385 || share > 0.44 {
		t.Fatalf("P0 share = %.3f, want ~0.412", share)
	}
}

func TestFullSpilloverWhenPriorityEmpty(t *testing.T) {
	clk := &fakeClock{}
	b := newTestBalancer(clk, Config{PanicThreshold: 1})
	p0 := NewHost("p0", 0, 100)
	p1 := NewHost("p1", 1, 100)
	b.AddHost(p0)
	b.AddHost(p1)
	b.MarkHealthy(p1) // P0 has zero healthy hosts

	counts, dones := pickN(b, 10000)
	releaseAll(dones)
	if counts[p0] != 0 {
		t.Fatalf("degraded P0 received %d picks, want 0", counts[p0])
	}
	if counts[p1] != 10000 {
		t.Fatalf("P1 received %d picks, want all 10000", counts[p1])
	}
}

func TestChoiceCountOneIsUniformRandom(t *testing.T) {
	clk := &fakeClock{}
	b := newTestBalancer(clk, Config{ChoiceCount: 1})
	hosts := make([]*Host, 4)
	for i := range hosts {
		hosts[i] = NewHost(string(rune('a'+i)), 0, 100)
		b.AddHost(hosts[i])
		b.MarkHealthy(hosts[i])
	}
	counts, dones := pickN(b, 40000)
	releaseAll(dones)
	for _, h := range hosts {
		share := float64(counts[h]) / 40000
		if share < 0.21 || share > 0.29 {
			t.Fatalf("host %s share = %.3f, want ~0.25 with ChoiceCount=1", h.Addr(), share)
		}
	}
}

func TestConcurrentPickRelease(t *testing.T) {
	clk := &fakeClock{}
	b := newTestBalancer(clk, Config{})
	hosts := make([]*Host, 8)
	for i := range hosts {
		hosts[i] = NewHost(string(rune('a'+i)), 0, 100)
		b.AddHost(hosts[i])
		b.MarkHealthy(hosts[i])
	}

	var wg sync.WaitGroup
	for g := 0; g < 32; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for i := 0; i < 2000; i++ {
				h, done := b.Pick()
				if h == nil {
					t.Error("Pick returned nil host")
					return
				}
				done()
				done() // idempotent: second call must not double-decrement
			}
		}()
	}
	wg.Wait()
	for _, h := range hosts {
		if got := h.Active(); got != 0 {
			t.Fatalf("host %s active = %d after all releases, want 0", h.Addr(), got)
		}
	}
}
