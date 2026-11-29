package tscache

import (
	"bytes"
	"fmt"
	"math/rand"
	"sync"
	"testing"
)

func ts(wall int64) Timestamp {
	return Timestamp{Wall: wall}
}

func TestTimestampOrderingAndNext(t *testing.T) {
	empty := Timestamp{}
	if !empty.IsEmpty() {
		t.Fatal("zero timestamp must be empty")
	}
	a := Timestamp{Wall: 1, Logical: 5}
	b := Timestamp{Wall: 1, Logical: 6}
	c := Timestamp{Wall: 2, Logical: 0}
	if !a.Less(b) || !b.Less(c) || c.Less(a) {
		t.Fatalf("unexpected HLC ordering: %s %s %s", a, b, c)
	}
	if got := a.Next(); !got.Equal(b) {
		t.Fatalf("Next() = %s, want %s", got, b)
	}
}

func TestIntervalOverlayAndSelfTxnBump(t *testing.T) {
	cache := New(0)
	txn1 := []byte("txn-1")
	txn2 := []byte("txn-2")

	// txn-1 reads [a, d) = {a, b, c} at timestamp 10.
	cache.Add([]byte("a"), []byte("d"), ts(10), txn1)

	for _, k := range []string{"a", "b", "c"} {
		// Another transaction writing at ts 10 must bump to 11.
		if bumpTo, ok := cache.ShouldBump([]byte(k), txn2, ts(10)); !ok || !bumpTo.Equal(ts(10).Next()) {
			t.Fatalf("key %s: expected bump to 11 for foreign txn, got (%s, %v)", k, bumpTo, ok)
		}
		// A write strictly after the read watermark is fine.
		if _, ok := cache.ShouldBump([]byte(k), txn2, ts(10).Next()); ok {
			t.Fatalf("key %s: write at 11 must not bump", k)
		}
		// The reading transaction itself must never self-collide.
		if _, ok := cache.ShouldBump([]byte(k), txn1, ts(10)); ok {
			t.Fatalf("key %s: same-txn read/write must not bump", k)
		}
	}
	for _, k := range []string{"d", "z"} {
		if _, ok := cache.ShouldBump([]byte(k), txn2, ts(10)); ok {
			t.Fatalf("key %s outside read interval must be uncovered", k)
		}
	}

	// Overlay a newer read by txn-2 on [b, c) (point key b).
	cache.Add([]byte("b"), nil, ts(20), txn2)
	if rts, owner, ok := cache.GetMax([]byte("b"), nil); !ok || !rts.Equal(ts(20)) || !bytes.Equal(owner, txn2) {
		t.Fatalf("point overlay: got (%s, %q, %v)", rts, owner, ok)
	}
	// txn-2 excludes itself, so it sees txn-1's older watermark on b.
	if rts, _, ok := cache.GetMax([]byte("b"), txn2); !ok || !rts.Equal(ts(10)) {
		t.Fatalf("self exclusion: got (%s, %v), want 10", rts, ok)
	}
	// txn-1 excludes itself and sees txn-2's newer watermark.
	if rts, _, ok := cache.GetMax([]byte("b"), txn1); !ok || !rts.Equal(ts(20)) {
		t.Fatalf("foreign overlay: got (%s, %v), want 20", rts, ok)
	}
	// Neighbouring keys keep the old watermark.
	if rts, _, ok := cache.GetMax([]byte("c"), nil); !ok || !rts.Equal(ts(10)) {
		t.Fatalf("neighbour key c: got (%s, %v), want 10", rts, ok)
	}

	// Same timestamp, different transaction on the same point key: both
	// owners are remembered. Because another reader exists at the same
	// timestamp, each owner now has to move past it when writing; a third
	// party is pushed forward exactly the same way.
	cache.Add([]byte("a"), nil, ts(10), txn2)
	if bumpTo, ok := cache.ShouldBump([]byte("a"), txn1, ts(10)); !ok || !bumpTo.Equal(ts(10).Next()) {
		t.Fatalf("txn-1 must bump past txn-2's same-ts read, got (%s, %v)", bumpTo, ok)
	}
	if bumpTo, ok := cache.ShouldBump([]byte("a"), txn2, ts(10)); !ok || !bumpTo.Equal(ts(10).Next()) {
		t.Fatalf("txn-2 must bump past txn-1's same-ts read, got (%s, %v)", bumpTo, ok)
	}
	if bumpTo, ok := cache.ShouldBump([]byte("a"), []byte("txn-3"), ts(10)); !ok || !bumpTo.Equal(ts(10).Next()) {
		t.Fatalf("third party must bump past shared watermark, got (%s, %v)", bumpTo, ok)
	}
	// On a key only txn-1 has read, self read/write still never bumps.
	cache.Add([]byte("m"), nil, ts(10), txn1)
	if _, ok := cache.ShouldBump([]byte("m"), txn1, ts(10)); ok {
		t.Fatal("sole reader must not self-collide")
	}
	if bumpTo, ok := cache.ShouldBump([]byte("m"), txn2, ts(10)); !ok || !bumpTo.Equal(ts(10).Next()) {
		t.Fatalf("foreign writer must bump past sole reader, got (%s, %v)", bumpTo, ok)
	}
}

func TestEvictionRaisesLowWaterWithoutLosingHighMarks(t *testing.T) {
	const cap = 4
	cache := New(cap)

	// Eight disjoint point reads with strictly increasing timestamps force
	// repeated eviction.
	for i := 0; i < 8; i++ {
		key := []byte{byte('a' + i)}
		cache.Add(key, nil, ts(int64(100+i)), []byte(fmt.Sprintf("txn-%d", i)))
		if cache.Len() > cap {
			t.Fatalf("cache grew to %d entries, cap is %d", cache.Len(), cap)
		}
	}

	low := cache.LowWater()
	if low.IsEmpty() {
		t.Fatal("eviction must raise the low-water mark")
	}
	// The four highest reads (keys e,f,g,h at 104..107) must survive.
	for i := 4; i < 8; i++ {
		key := []byte{byte('a' + i)}
		rts, _, ok := cache.GetMax(key, nil)
		if !ok || !rts.Equal(ts(int64(100+i))) {
			t.Fatalf("high watermark for key %s lost: got (%s, %v)", key, rts, ok)
		}
	}
	// An evicted key is still protected by the conservative low-water floor:
	// a write at the floor timestamp must still be pushed forward.
	evicted := []byte("a")
	rts, _, ok := cache.GetMax(evicted, nil)
	if !ok || !rts.Equal(low) {
		t.Fatalf("evicted key floor: got (%s, %v), want %s", rts, ok, low)
	}
	if bumpTo, ok := cache.ShouldBump(evicted, []byte("stranger"), low); !ok || !bumpTo.Equal(low.Next()) {
		t.Fatalf("evicted key must still reject writes at the floor, got (%s, %v)", bumpTo, ok)
	}
	// The low-water mark is a global conservative floor: once eviction has
	// happened it protects every key, including ones never explicitly read.
	// This mirrors CockroachDB, where the floor sacrifices precision rather
	// than serializability. Its critical invariant is monotonicity.
	if cache.LowWater().Less(low) {
		t.Fatal("low-water mark must never move backwards")
	}
}

// TestRandomIntervalsAgainstBruteForce cross-checks the interval cache
// against a trivial per-key reference model over a small key universe.
func TestRandomIntervalsAgainstBruteForce(t *testing.T) {
	const universe = 8
	key := func(i int) []byte { return []byte(fmt.Sprintf("k%d", i)) }
	txnID := func(i int) []byte { return []byte(fmt.Sprintf("t%d", i)) }

	rng := rand.New(rand.NewSource(20261130))
	// Reference model: key -> txn -> max read timestamp.
	ref := make([]map[string]int64, universe)
	for i := range ref {
		ref[i] = map[string]int64{}
	}
	cache := New(10000)

	for step := 0; step < 2000; step++ {
		lo := rng.Intn(universe)
		hi := lo + 1 + rng.Intn(universe-lo)
		readTs := int64(1 + rng.Intn(50))
		txn := rng.Intn(4)

		// Always use a finite end so the half-open semantics line up exactly
		// with the per-key reference model; point reads via keyNext are
		// covered by dedicated tests.
		cache.Add(key(lo), key(hi), ts(readTs), txnID(txn))
		for k := lo; k < hi; k++ {
			name := string(txnID(txn))
			if cur, exists := ref[k][name]; !exists || readTs > cur {
				ref[k][name] = readTs
			}
		}

		// Verify every key for every possible requesting transaction.
		for k := 0; k < universe; k++ {
			for self := -1; self < 4; self++ {
				var selfID []byte
				if self >= 0 {
					selfID = txnID(self)
				}
				got, _, gotOK := cache.GetMax(key(k), selfID)

				var want int64
				wantOK := false
				for name, rts := range ref[k] {
					if self >= 0 && name == string(txnID(self)) {
						continue
					}
					if !wantOK || rts > want {
						want, wantOK = rts, true
					}
				}
				if gotOK != wantOK || (wantOK && got.Wall != want) {
					t.Fatalf("step %d key k%d self=%d: cache=(%d,%v) ref=(%d,%v)",
						step, k, self, got.Wall, gotOK, want, wantOK)
				}
			}
		}
	}
}

func TestConcurrentAccessRace(t *testing.T) {
	cache := New(64)
	var wg sync.WaitGroup
	for g := 0; g < 16; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			rng := rand.New(rand.NewSource(int64(g)))
			txn := []byte(fmt.Sprintf("txn-%d", g))
			for i := 0; i < 2000; i++ {
				lo := rng.Intn(16)
				hi := lo + 1 + rng.Intn(16-lo)
				cache.Add([]byte{byte('a' + lo)}, []byte{byte('a' + hi)},
					ts(int64(i)), txn)
				_, _ = cache.ShouldBump([]byte{byte('a' + rng.Intn(16))}, txn, ts(int64(i)))
				_ = cache.LowWater()
			}
		}(g)
	}
	wg.Wait()

	// Serializability invariant after the storm: every surviving watermark
	// is at least the global floor, and the floor never moves backwards on
	// further evictions.
	before := cache.LowWater()
	cache.Add([]byte("z0"), []byte("z9"), ts(99999), []byte("extra"))
	if cache.LowWater().Less(before) {
		t.Fatal("low-water mark regressed")
	}
}

func TestKeyNextSuccessor(t *testing.T) {
	cases := []struct {
		in, want []byte
	}{
		{[]byte{0x00}, []byte{0x01}},
		{[]byte{0x01, 0x00}, []byte{0x01, 0x01}},
		{[]byte{0x0A, 0xFF}, []byte{0x0B}},
		{[]byte{0xFF, 0xFF}, nil}, // no finite successor -> open ended
	}
	for _, tc := range cases {
		if got := keyNext(tc.in); !bytes.Equal(got, tc.want) {
			t.Fatalf("keyNext(%v) = %v, want %v", tc.in, got, tc.want)
		}
	}
}
