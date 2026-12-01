package session

import (
	"bytes"
	"errors"
	"sync"
	"testing"
	"time"
)

// patternReader fills keys with a per-call varying pattern so generations
// differ while zeroing remains observable through a retained backing array.
func patternReader(seed byte) func([]byte) (int, error) {
	var call uint64
	return func(b []byte) (int, error) {
		call++
		for i := range b {
			b[i] = seed + byte(call*17) + byte(i)
		}
		return len(b), nil
	}
}

func TestKeyRingInitialRoles(t *testing.T) {
	now := time.Unix(1700000000, 0).UTC()
	r := NewKeyRingWithRandomness(time.Hour, patternReader(0x10), now)
	curr := r.Current()
	next := r.Next()
	prev := r.Previous()
	if curr == nil || next == nil || prev != nil {
		t.Fatalf("initial roles: curr=%v next=%v prev=%v", curr, next, prev)
	}
	if curr.ID != 1 || next.ID != 2 {
		t.Fatalf("initial IDs curr=%d next=%d", curr.ID, next.ID)
	}
	if len(curr.Key) != KeySize || len(next.Key) != KeySize {
		t.Fatal("key sizes wrong")
	}
	if bytes.Equal(curr.Key, next.Key) {
		t.Fatal("current and next keys must differ")
	}
}

func TestThreeGenerationSmoothSwitch(t *testing.T) {
	t0 := time.Unix(1700000000, 0).UTC()
	r := NewKeyRingWithRandomness(30*time.Minute, patternReader(0x20), t0)

	gen1Key := append([]byte(nil), r.current.Key...)
	gen1Backing := r.current.Key // shares backing array for zeroing observation

	// First rotation at t0+1m: gen1 becomes Previous with 30m overlap.
	t1 := t0.Add(time.Minute)
	newCurrentID := r.Rotate(t1)
	if newCurrentID != 2 {
		t.Fatalf("new current ID=%d want 2", newCurrentID)
	}
	if r.current.ID != 2 || r.previous.ID != 1 || r.next.ID != 3 {
		t.Fatalf("roles after rotate: prev=%d curr=%d next=%d",
			r.previous.ID, r.current.ID, r.next.ID)
	}
	if !r.previous.ExpiresAt.Equal(t1.Add(30 * time.Minute)) {
		t.Fatalf("previous expiry=%v want %v", r.previous.ExpiresAt, t1.Add(30*time.Minute))
	}
	if !r.current.ExpiresAt.IsZero() || !r.next.ExpiresAt.IsZero() {
		t.Fatal("active generations must have no expiry")
	}

	// Old current key remains resolvable for in-flight sessions during overlap.
	k1, err := r.KeyForGeneration(1)
	if err != nil || !bytes.Equal(k1, gen1Key) {
		t.Fatalf("previous gen key lookup err=%v match=%v", err, bytes.Equal(k1, gen1Key))
	}
	if k2, err := r.KeyForGeneration(2); err != nil || len(k2) != KeySize {
		t.Fatalf("current gen key lookup err=%v", err)
	}
	if k3, err := r.KeyForGeneration(3); err != nil || len(k3) != KeySize {
		t.Fatalf("next gen key lookup err=%v", err)
	}

	// Before deadline purge removes nothing.
	if purged := r.PurgeExpired(t1.Add(29 * time.Minute)); len(purged) != 0 {
		t.Fatalf("early purge removed %v", purged)
	}
	if r.Previous() == nil {
		t.Fatal("previous must survive before expiry")
	}

	// At/after the deadline the old session is zeroed and dropped.
	deadline := t1.Add(30 * time.Minute)
	purged := r.PurgeExpired(deadline)
	if len(purged) != 1 || purged[0] != 1 {
		t.Fatalf("purge at deadline returned %v want [1]", purged)
	}
	if r.Previous() != nil {
		t.Fatal("previous slot must be nil after expiry purge")
	}
	for _, b := range gen1Backing {
		if b != 0 {
			t.Fatalf("old generation key byte not zeroed: %x", b)
		}
	}
	if _, err := r.KeyForGeneration(1); err != ErrUnknownGeneration {
		t.Fatalf("expired gen lookup err=%v want ErrUnknownGeneration", err)
	}

	// Second rotation promotes gen2 to Previous and gen3 to Current, mints gen4.
	t2 := deadline.Add(time.Minute)
	if id := r.Rotate(t2); id != 3 {
		t.Fatalf("second rotation current ID=%d want 3", id)
	}
	if r.previous.ID != 2 || r.current.ID != 3 || r.next.ID != 4 {
		t.Fatalf("roles after second rotate: prev=%d curr=%d next=%d",
			r.previous.ID, r.current.ID, r.next.ID)
	}
	if _, err := r.KeyForGeneration(2); err != nil {
		t.Fatalf("still-overlapping gen2 must be usable: %v", err)
	}
}

func TestRotateBeforeTTLExpiryEvictsOlderGeneration(t *testing.T) {
	t0 := time.Unix(1700000000, 0).UTC()
	r := NewKeyRingWithRandomness(time.Hour, patternReader(0x40), t0)
	firstCurrBacking := r.current.Key

	r.Rotate(t0.Add(time.Second))     // gen1 -> previous (expires t0+1h+1s)
	r.Rotate(t0.Add(2 * time.Second)) // gen2 -> previous; gen1 evicted

	if r.previous.ID != 2 || r.current.ID != 3 || r.next.ID != 4 {
		t.Fatalf("unexpected roles: prev=%d curr=%d next=%d",
			r.previous.ID, r.current.ID, r.next.ID)
	}
	for _, b := range firstCurrBacking {
		if b != 0 {
			t.Fatal("evicted two-generation-old key was not zeroed")
		}
	}
	if _, err := r.KeyForGeneration(1); err != ErrUnknownGeneration {
		t.Fatalf("evicted gen1 lookup err=%v want ErrUnknownGeneration", err)
	}
	// The current previous (gen2) is still live.
	if _, err := r.KeyForGeneration(2); err != nil {
		t.Fatalf("gen2 should still be live: %v", err)
	}
}

func TestKeyRingZeroWipesAll(t *testing.T) {
	r := NewKeyRingWithRandomness(time.Minute, patternReader(0x50), time.Now())
	currBacking := r.current.Key
	nextBacking := r.next.Key
	r.Rotate(time.Now())
	prevBacking := r.previous.Key

	r.Zero()
	if r.Current() != nil || r.Previous() != nil || r.Next() != nil {
		t.Fatal("roles must be empty after Zero")
	}
	for _, b := range currBacking {
		if b != 0 {
			t.Fatal("current key not zeroed")
		}
	}
	for _, b := range nextBacking {
		if b != 0 {
			t.Fatal("next key not zeroed")
		}
	}
	for _, b := range prevBacking {
		if b != 0 {
			t.Fatal("previous key not zeroed")
		}
	}
	if _, err := r.CurrentKey(); err != ErrUnknownGeneration {
		t.Fatalf("CurrentKey after Zero err=%v", err)
	}
}

func TestKeyRingConcurrentRace(t *testing.T) {
	r := NewKeyRing(time.Minute)
	var wg sync.WaitGroup
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			now := time.Now()
			for i := 0; i < 200; i++ {
				switch i % 4 {
				case 0:
					r.Rotate(now.Add(time.Duration(i) * time.Millisecond))
				case 1:
					r.PurgeExpired(now.Add(time.Hour))
				case 2:
					_ = r.Current()
					_ = r.Previous()
					_ = r.Next()
				default:
					c := r.Current()
					if c != nil {
						if _, err := r.KeyForGeneration(c.ID); err != nil &&
							!errors.Is(err, ErrUnknownGeneration) &&
							!errors.Is(err, ErrGenerationExpired) {
							t.Errorf("KeyForGeneration(current %d): %v", c.ID, err)
						}
					}
				}
			}
		}(g)
	}
	wg.Wait()
	c := r.Current()
	if c == nil || len(c.Key) != KeySize {
		t.Fatal("ring must retain a valid current generation")
	}
}

func TestKeyRingRandomKeysAreDistinct(t *testing.T) {
	r := NewKeyRing(time.Minute)
	seen := make(map[string]bool)
	for i := 0; i < 10; i++ {
		c := r.Current()
		if seen[string(c.Key)] {
			t.Fatalf("duplicate random current key at rotation %d", i)
		}
		seen[string(c.Key)] = true
		r.Rotate(time.Now().Add(time.Duration(i) * time.Second))
	}
}
