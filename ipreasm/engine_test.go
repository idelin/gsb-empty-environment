package ipreasm

import (
	"bytes"
	"errors"
	"net/netip"
	"testing"
	"time"
)

var testSrc = netip.MustParseAddr("10.0.0.1")
var testDst = netip.MustParseAddr("10.0.0.2")
var testSrc6 = netip.MustParseAddr("2001:db8::1")
var testDst6 = netip.MustParseAddr("2001:db8::2")

func v4Key(id uint32) Key {
	return Key{Family: IPv4, Src: testSrc, Dst: testDst, Protocol: 17, ID: id}
}

func v6Key(id uint32) Key {
	return Key{Family: IPv6, Src: testSrc6, Dst: testDst6, ID: id}
}

type clock struct{ t time.Time }

func (c *clock) now() time.Time { return c.t }

func testEngine(policy Policy) *Engine {
	return NewEngine(Config{
		OverlapPolicy:        policy,
		MaxMemory:            1 << 20,
		MaxFragmentsPerQueue: 32,
		ReassemblyTimeout:    time.Minute,
		MinFragmentSize:      8,
	})
}

func bytesRange(lo, hi byte) []byte {
	b := make([]byte, hi-lo)
	for i := range b {
		b[i] = lo + byte(i)
	}
	return b
}

// TestBasicV4Reassembly reassembles three out-of-order, non-overlapping
// fragments and checks the exact payload and completion semantics.
func TestBasicV4Reassembly(t *testing.T) {
	e := testEngine(PolicyFirstWins)
	key := v4Key(42)
	original := bytesRange(0, 40)

	// Middle, final, first: fully out of order.
	if dg, err := e.Process(Fragment{Key: key, Offset: 16, MoreFragments: true, Payload: original[16:32], HeaderLen: 20}); err != nil || dg != nil {
		t.Fatalf("middle fragment: dg=%v err=%v", dg, err)
	}
	if dg, err := e.Process(Fragment{Key: key, Offset: 32, MoreFragments: false, Payload: original[32:40], HeaderLen: 20}); err != nil || dg != nil {
		t.Fatalf("final fragment: dg=%v err=%v", dg, err)
	}
	dg, err := e.Process(Fragment{Key: key, Offset: 0, MoreFragments: true, Payload: original[0:16], HeaderLen: 20})
	if err != nil {
		t.Fatalf("first fragment: %v", err)
	}
	if dg == nil || !bytes.Equal(dg.Payload, original) {
		t.Fatalf("reassembly mismatch: %v", dg)
	}
	if dg.Protocol != 17 || dg.Key != key {
		t.Fatalf("metadata mismatch: %+v", dg)
	}
	if st := e.Stats(); st.Completed != 1 || st.ActiveQueues != 0 {
		t.Fatalf("stats mismatch: %+v", st)
	}
}

// TestIncompleteStaysQueued verifies that a missing hole keeps the queue open.
func TestIncompleteStaysQueued(t *testing.T) {
	e := testEngine(PolicyFirstWins)
	key := v4Key(7)
	if dg, err := e.Process(Fragment{Key: key, Offset: 0, MoreFragments: true, Payload: make([]byte, 16)}); err != nil || dg != nil {
		t.Fatalf("unexpected completion: %v %v", dg, err)
	}
	if dg, err := e.Process(Fragment{Key: key, Offset: 24, MoreFragments: false, Payload: make([]byte, 8)}); err != nil || dg != nil {
		t.Fatalf("unexpected completion: %v %v", dg, err)
	}
	if st := e.Stats(); st.ActiveQueues != 1 || st.Completed != 0 {
		t.Fatalf("queue should remain open: %+v", st)
	}
}

// TestOverlapMatrix exercises full containment, left overlap, right overlap and
// a fragment spanning multiple holes under both adjudication policies.

func TestOverlapMatrix(t *testing.T) {
	mkFrag := func(key Key, off int, more bool, data ...byte) Fragment {
		return Fragment{Key: key, Offset: off, MoreFragments: more, Payload: data}
	}
	t.Run("spans_multiple_holes", func(t *testing.T) {
		// Scenario: base fragments cover 0..7, 16..31 and the final 40..47,
		// establishing total length 48 with holes 8..15 and 32..39 still open.
		// Overlap fragments are all delivered before either hole is fully closed.
		setup := func(e *Engine, key Key) {
			t.Helper()
			feed := func(off int, more bool, data ...byte) {
				t.Helper()
				if dg, err := e.Process(mkFrag(key, off, more, data...)); err != nil || dg != nil {
					t.Fatalf("setup off=%d: dg=%v err=%v", off, dg, err)
				}
			}
			feed(0, true, bytesRange(0, 8)...)
			feed(16, true, bytesRange(16, 32)...)
			feed(40, false, bytesRange(40, 48)...)
		}

		t.Run("first_wins", func(t *testing.T) {
			e := testEngine(PolicyFirstWins)
			key := v4Key(100)
			setup(e, key)
			// Left overlap 8..23: fills hole 8..15, overlaps base 16..23.
			e.Process(mkFrag(key, 8, true, bytes.Repeat([]byte{0xEE}, 16)...))
			// Fully contained duplicate entirely inside covered space 16..23.
			e.Process(mkFrag(key, 16, true, bytes.Repeat([]byte{0xDD}, 8)...))
			// Contained duplicate inside covered space 24..31.
			e.Process(mkFrag(key, 24, true, bytes.Repeat([]byte{0xBB}, 8)...))
			// Right overlap 32..47: fills the last hole 32..39 and completes.
			dg, err := e.Process(mkFrag(key, 32, true, bytes.Repeat([]byte{0xCC}, 16)...))
			if err != nil || dg == nil {
				t.Fatalf("expected completion, got dg=%v err=%v", dg, err)
			}
			want := bytesRange(0, 48)
			copy(want[8:16], bytes.Repeat([]byte{0xEE}, 8))  // EE first wrote the hole
			copy(want[32:40], bytes.Repeat([]byte{0xCC}, 8)) // CC first wrote the hole
			if !bytes.Equal(dg.Payload, want) {
				t.Fatalf("first-wins must keep the first writer of each byte, got %v", dg.Payload)
			}
		})

		t.Run("last_wins", func(t *testing.T) {
			e := testEngine(PolicyLastWins)
			key := v4Key(101)
			setup(e, key)
			e.Process(mkFrag(key, 8, true, bytes.Repeat([]byte{0xEE}, 16)...))
			e.Process(mkFrag(key, 16, true, bytes.Repeat([]byte{0xDD}, 8)...))
			e.Process(mkFrag(key, 24, true, bytes.Repeat([]byte{0xBB}, 8)...))
			dg, err := e.Process(mkFrag(key, 32, true, bytes.Repeat([]byte{0xCC}, 16)...))
			if err != nil || dg == nil {
				t.Fatalf("expected completion, got dg=%v err=%v", dg, err)
			}
			want := bytesRange(0, 48)
			copy(want[8:16], bytes.Repeat([]byte{0xEE}, 8))   // EE first writes the hole
			copy(want[16:24], bytes.Repeat([]byte{0xDD}, 8))  // DD overwrites 16..23
			copy(want[32:48], bytes.Repeat([]byte{0xCC}, 16)) // CC overwrites the final region
			copy(want[24:32], bytes.Repeat([]byte{0xBB}, 8))  // BB first writes the last hole
			if !bytes.Equal(dg.Payload, want) {
				t.Fatalf("last-wins overwrite mismatch:\n got %v\nwant %v", dg.Payload, want)
			}
		})

		for _, policy := range []Policy{PolicyFirstWins, PolicyLastWins} {
			e := testEngine(policy)
			key := v4Key(102)
			// Cover 8..15 and 24..31, leaving holes 0..7, 16..23, 32..39.
			e.Process(mkFrag(key, 8, true, bytesRange(8, 16)...))
			e.Process(mkFrag(key, 24, true, bytesRange(24, 32)...))
			// One fragment spanning every hole and covered region: 0..39 final.
			dg, err := e.Process(mkFrag(key, 0, false, bytesRange(0, 40)...))
			if err != nil || dg == nil {
				t.Fatalf("policy %d: expected completion, got %v %v", policy, dg, err)
			}
			want := bytesRange(0, 40)
			if policy == PolicyFirstWins {
				copy(want[8:16], bytesRange(8, 16))
				copy(want[24:32], bytesRange(24, 32))
			}
			if !bytes.Equal(dg.Payload, want) {
				t.Fatalf("policy %d mismatch: %v", policy, dg.Payload)
			}
		}
	})
}

// TestRFC5722IPv6OverlapDrop requires any overlapping IPv6 fragment to drop
// the entire queue immediately.
func TestRFC5722IPv6OverlapDrop(t *testing.T) {
	e := testEngine(PolicyRFC5722)
	key := v6Key(9001)
	frag := func(off int, more bool, n int) Fragment {
		return Fragment{Key: key, Offset: off, MoreFragments: more, Payload: make([]byte, n), NextHeader: 6}
	}
	if dg, err := e.Process(frag(0, true, 16)); err != nil || dg != nil {
		t.Fatalf("first fragment: %v %v", dg, err)
	}
	// Left overlap 8..15, sharing bytes with the first fragment.
	_, err := e.Process(frag(8, true, 8))
	if !errors.Is(err, ErrOverlapDropped) {
		t.Fatalf("expected ErrOverlapDropped, got %v", err)
	}
	if st := e.Stats(); st.ActiveQueues != 0 || st.OverlapDrops != 1 || st.SecurityDrops != 1 {
		t.Fatalf("queue must be gone after strict drop: %+v", st)
	}
	// A subsequent legitimate fragment starts a fresh queue and must not see
	// stale state from the dropped queue.
	dg, err := e.Process(frag(0, false, 8))
	if err != nil || dg == nil || len(dg.Payload) != 8 || dg.Protocol != 6 {
		t.Fatalf("fresh queue after drop failed: dg=%v err=%v", dg, err)
	}
}

// TestRFC5722AcceptsDisjoint confirms strict mode still accepts disjoint
// fragments and completes normally.
func TestRFC5722AcceptsDisjoint(t *testing.T) {
	e := testEngine(PolicyRFC5722)
	key := v6Key(9002)
	feed := func(off int, more bool, n int) (*Datagram, error) {
		return e.Process(Fragment{Key: key, Offset: off, MoreFragments: more, Payload: make([]byte, n), NextHeader: 17})
	}
	if dg, err := feed(16, true, 8); err != nil || dg != nil {
		t.Fatalf("middle: %v %v", dg, err)
	}
	if dg, err := feed(0, true, 16); err != nil || dg != nil {
		t.Fatalf("first: %v %v", dg, err)
	}
	dg, err := feed(24, false, 8)
	if err != nil || dg == nil || len(dg.Payload) != 32 {
		t.Fatalf("completion failed: dg=%v err=%v", dg, err)
	}
}

// TestConflictingFinalFragments rejects a second MF=0 fragment with a
// different total length and drops the queue.
func TestConflictingFinalFragments(t *testing.T) {
	e := testEngine(PolicyFirstWins)
	key := v4Key(55)
	feed := func(off int, more bool, n int) (*Datagram, error) {
		return e.Process(Fragment{Key: key, Offset: off, MoreFragments: more, Payload: make([]byte, n), HeaderLen: 20})
	}
	if dg, err := feed(0, true, 8); err != nil || dg != nil {
		t.Fatalf("first: %v %v", dg, err)
	}
	if dg, err := feed(16, false, 8); err != nil || dg != nil {
		t.Fatalf("final total=24 with hole 8..15: %v %v", dg, err)
	}
	// Second final fragment claiming total 32.
	_, err := feed(24, false, 8)
	if !errors.Is(err, ErrConflictingFinal) {
		t.Fatalf("expected ErrConflictingFinal, got %v", err)
	}
	if st := e.Stats(); st.ActiveQueues != 0 {
		t.Fatalf("conflicting final must drop the queue: %+v", st)
	}

	// A second MF=0 fragment agreeing on the total length is not an error.
	e2 := testEngine(PolicyFirstWins)
	if dg, err := e2.Process(Fragment{Key: key, Offset: 0, MoreFragments: true, Payload: make([]byte, 8), HeaderLen: 20}); err != nil || dg != nil {
		t.Fatalf("e2 first: %v %v", dg, err)
	}
	// Final establishes total length 24 while 8..15 is still a hole.
	if dg, err := e2.Process(Fragment{Key: key, Offset: 16, MoreFragments: false, Payload: make([]byte, 8), HeaderLen: 20}); err != nil || dg != nil {
		t.Fatalf("e2 final: %v %v", dg, err)
	}
	// Duplicate final fragment with the identical total length is accepted.
	if dg, err := e2.Process(Fragment{Key: key, Offset: 16, MoreFragments: false, Payload: make([]byte, 8), HeaderLen: 20}); err != nil || dg != nil {
		t.Fatalf("e2 duplicate final: %v %v", dg, err)
	}
	// The middle fragment closes the last hole and completes reassembly.
	dg, err := e2.Process(Fragment{Key: key, Offset: 8, MoreFragments: true, Payload: make([]byte, 8), HeaderLen: 20})
	if err != nil || dg == nil || len(dg.Payload) != 24 {
		t.Fatalf("same-length final should complete: dg=%v err=%v", dg, err)
	}
}

// TestFragmentBeyondTotal drops a queue when any fragment extends past the
// total established by the final fragment.
func TestFragmentBeyondTotal(t *testing.T) {
	e := testEngine(PolicyFirstWins)
	key := v4Key(56)
	header := 20
	e.Process(Fragment{Key: key, Offset: 0, MoreFragments: true, Payload: make([]byte, 8), HeaderLen: header})
	// Final fragment establishes total payload length 24 while bytes 8..15 stay missing.
	if dg, err := e.Process(Fragment{Key: key, Offset: 16, MoreFragments: false, Payload: make([]byte, 8), HeaderLen: header}); err != nil || dg != nil {
		t.Fatalf("final: %v %v", dg, err)
	}
	// Late fragment ending at 32 > 24.
	_, err := e.Process(Fragment{Key: key, Offset: 24, MoreFragments: true, Payload: make([]byte, 8), HeaderLen: header})
	if !errors.Is(err, ErrBeyondTotal) {
		t.Fatalf("expected ErrBeyondTotal, got %v", err)
	}
	if st := e.Stats(); st.ActiveQueues != 0 {
		t.Fatalf("queue must be dropped: %+v", st)
	}
}

// TestTeardropBounds covers the classic Teardrop family: offset+size overflow
// semantics, IPv4 header-inclusive overflow, unaligned non-first offsets and
// non-multiple-of-8 MF payloads.
func TestTeardropBounds(t *testing.T) {
	e := testEngine(PolicyFirstWins)
	key := v4Key(77)
	header := 20

	// offset + payload beyond 65535.
	if _, err := e.Process(Fragment{Key: key, Offset: 65528, MoreFragments: true, Payload: make([]byte, 16), HeaderLen: header}); !errors.Is(err, ErrOffsetOverflow) {
		t.Fatalf("payload overflow: %v", err)
	}
	// Header-inclusive overflow: payload end 65520 + 20 > 65535.
	if _, err := e.Process(Fragment{Key: key, Offset: 65520 - 8, MoreFragments: true, Payload: make([]byte, 8), HeaderLen: header}); !errors.Is(err, ErrOffsetOverflow) {
		t.Fatalf("header-inclusive overflow: %v", err)
	}
	// Same payload range must be legal for IPv6 (no header length term).
	if dg, err := e.Process(Fragment{Key: v6Key(77), Offset: 65520 - 8, MoreFragments: true, Payload: make([]byte, 8)}); err != nil || dg != nil {
		t.Fatalf("ipv6 headerless bound: %v %v", dg, err)
	}
	// Non-first offset not aligned to 8.
	if _, err := e.Process(Fragment{Key: key, Offset: 4, MoreFragments: true, Payload: make([]byte, 8), HeaderLen: header}); !errors.Is(err, ErrUnalignedOffset) {
		t.Fatalf("unaligned offset: %v", err)
	}
	// MF=1 payload not a multiple of 8 (classic tiny overlapping teardrop).
	if _, err := e.Process(Fragment{Key: key, Offset: 8, MoreFragments: true, Payload: make([]byte, 6), HeaderLen: header}); !errors.Is(err, ErrBadAlignment) {
		t.Fatalf("bad alignment: %v", err)
	}
	// Non-first fragment below the minimum size policy.
	if _, err := e.Process(Fragment{Key: key, Offset: 8, MoreFragments: false, Payload: make([]byte, 4), HeaderLen: header}); !errors.Is(err, ErrFragmentTooSmall) {
		t.Fatalf("minimum fragment size: %v", err)
	}
}

// TestMemoryLRUEviction verifies that full-memory pressure evicts the least
// recently used unfinished queue and that active queues are protected.
func TestMemoryLRUEviction(t *testing.T) {
	e := NewEngine(Config{
		OverlapPolicy:        PolicyFirstWins,
		MaxMemory:            64,
		MaxFragmentsPerQueue: 32,
		ReassemblyTimeout:    time.Minute,
		MinFragmentSize:      0,
	})
	queueA := v4Key(1)
	queueB := v4Key(2)
	queueC := v4Key(3)

	open := func(key Key, off, n int) {
		t.Helper()
		if dg, err := e.Process(Fragment{Key: key, Offset: off, MoreFragments: true, Payload: make([]byte, n), HeaderLen: 20}); err != nil || dg != nil {
			t.Fatalf("open queue: dg=%v err=%v", dg, err)
		}
	}
	open(queueA, 0, 32) // mem 32
	open(queueB, 0, 32) // mem 64
	// Touch A so B becomes the LRU victim.
	open(queueA, 32, 0)
	open(queueC, 0, 16) // forces eviction of B

	if st := e.Stats(); st.MemoryUsed != 48 || st.LRUEvictions != 1 {
		t.Fatalf("eviction accounting wrong: %+v", st)
	}
	if _, ok := e.queues[queueB]; ok {
		t.Fatal("LRU queue B must have been evicted")
	}
	if _, ok := e.queues[queueA]; !ok {
		t.Fatal("recent queue A must survive")
	}

	// A fragment larger than the whole pool is rejected after all other
	// queues are evicted.
	_, err := e.Process(Fragment{Key: v4Key(9), Offset: 0, MoreFragments: true, Payload: make([]byte, 128), HeaderLen: 20})
	if !errors.Is(err, ErrMemoryLimit) {
		t.Fatalf("expected ErrMemoryLimit, got %v", err)
	}
	if st := e.Stats(); st.ActiveQueues != 0 {
		t.Fatalf("oversized fragment must evict every queue: %+v", st)
	}
}

// TestPerQueueFragmentLimit verifies the single-queue fragment cap.
func TestPerQueueFragmentLimit(t *testing.T) {
	e := NewEngine(Config{
		OverlapPolicy:        PolicyFirstWins,
		MaxMemory:            1 << 20,
		MaxFragmentsPerQueue: 3,
		ReassemblyTimeout:    time.Minute,
		MinFragmentSize:      0,
	})
	key := v4Key(88)
	feed := func(off int) {
		t.Helper()
		if dg, err := e.Process(Fragment{Key: key, Offset: off, MoreFragments: true, Payload: make([]byte, 8), HeaderLen: 20}); err != nil || dg != nil {
			t.Fatalf("feed %d: dg=%v err=%v", off, dg, err)
		}
	}
	feed(0)
	feed(8)
	feed(16)
	_, err := e.Process(Fragment{Key: key, Offset: 24, MoreFragments: false, Payload: make([]byte, 8), HeaderLen: 20})
	if !errors.Is(err, ErrQueueFragmentLimit) {
		t.Fatalf("expected ErrQueueFragmentLimit, got %v", err)
	}
	if st := e.Stats(); st.ActiveQueues != 0 {
		t.Fatalf("capped queue must be dropped: %+v", st)
	}
}

// TestTimeoutEvents verifies timeout reclamation and the ICMP warrant rule:
// the time-exceeded event is only warranted when an offset-0 fragment exists.
func TestTimeoutEvents(t *testing.T) {
	clk := &clock{t: time.Unix(1000, 0)}
	e := NewEngine(Config{
		OverlapPolicy:        PolicyFirstWins,
		MaxMemory:            1 << 20,
		MaxFragmentsPerQueue: 32,
		ReassemblyTimeout:    50 * time.Millisecond,
		MinFragmentSize:      0,
		Now:                  clk.now,
	})
	withFirst := v4Key(1)
	withoutFirst := v4Key(2)
	v6Queue := v6Key(3)

	if dg, err := e.Process(Fragment{Key: withFirst, Offset: 0, MoreFragments: true, Payload: []byte("prefix-payload!!"), HeaderLen: 20, ReceivedAt: clk.t}); err != nil || dg != nil {
		t.Fatalf("withFirst: %v %v", dg, err)
	}
	if dg, err := e.Process(Fragment{Key: withoutFirst, Offset: 8, MoreFragments: false, Payload: make([]byte, 8), HeaderLen: 20, ReceivedAt: clk.t}); err != nil || dg != nil {
		t.Fatalf("withoutFirst: %v %v", dg, err)
	}
	if dg, err := e.Process(Fragment{Key: v6Queue, Offset: 0, MoreFragments: true, Payload: make([]byte, 16), NextHeader: 58, ReceivedAt: clk.t}); err != nil || dg != nil {
		t.Fatalf("v6Queue: %v %v", dg, err)
	}

	clk.t = clk.t.Add(60 * time.Millisecond)
	events := e.Sweep()
	if len(events) != 3 {
		t.Fatalf("expected 3 timeout events, got %d", len(events))
	}
	byKey := map[Key]TimeoutEvent{}
	for _, ev := range events {
		byKey[ev.Key] = ev
	}
	ev := byKey[withFirst]
	if !ev.ICMPWarrant || string(ev.OriginalDatagramPrefix) != "prefix-payload!!" {
		t.Fatalf("ICMP-warranted event wrong: %+v", ev)
	}
	ev = byKey[withoutFirst]
	if ev.ICMPWarrant || ev.OriginalDatagramPrefix != nil {
		t.Fatalf("event without first fragment must not warrant ICMP: %+v", ev)
	}
	ev = byKey[v6Queue]
	if !ev.ICMPWarrant || ev.Family != IPv6 || ev.Protocol != 58 {
		t.Fatalf("ipv6 event wrong: %+v", ev)
	}
	if st := e.Stats(); st.ActiveQueues != 0 || st.Timeouts != 3 || st.MemoryUsed != 0 {
		t.Fatalf("post-sweep stats wrong: %+v", st)
	}

	// A second sweep with no queues is a no-op.
	if events := e.Sweep(); len(events) != 0 {
		t.Fatalf("expected no events, got %d", len(events))
	}
}

// TestTimeoutDoesNotKillFreshQueue ensures the timeout boundary is measured
// from first-seen and active reassembly still completes.
func TestTimeoutDoesNotKillFreshQueue(t *testing.T) {
	clk := &clock{t: time.Unix(2000, 0)}
	e := NewEngine(Config{
		OverlapPolicy:        PolicyFirstWins,
		MaxMemory:            1 << 20,
		MaxFragmentsPerQueue: 32,
		ReassemblyTimeout:    time.Second,
		MinFragmentSize:      0,
		Now:                  clk.now,
	})
	key := v4Key(4)
	feed := func(off int, more bool, n int) *Datagram {
		t.Helper()
		dg, err := e.Process(Fragment{Key: key, Offset: off, MoreFragments: more, Payload: make([]byte, n), HeaderLen: 20, ReceivedAt: clk.t})
		if err != nil {
			t.Fatalf("feed: %v", err)
		}
		return dg
	}
	feed(0, true, 16)
	clk.t = clk.t.Add(500 * time.Millisecond)
	e.Sweep()
	feed(16, true, 8)
	clk.t = clk.t.Add(400 * time.Millisecond)
	dg := feed(24, false, 8)
	if dg == nil || len(dg.Payload) != 32 {
		t.Fatalf("fresh queue should still reassemble: %v", dg)
	}
}

// TestKeyIsolation ensures distinct five-tuples never share reassembly state.
func TestKeyIsolation(t *testing.T) {
	e := testEngine(PolicyFirstWins)
	base := v4Key(1)
	otherID := v4Key(2)
	otherProto := Key{Family: IPv4, Src: testSrc, Dst: testDst, Protocol: 6, ID: 1}
	otherDst := Key{Family: IPv4, Src: testSrc, Dst: netip.MustParseAddr("10.0.0.9"), Protocol: 17, ID: 1}
	otherV6 := v6Key(1)

	for _, key := range []Key{base, otherID, otherProto, otherDst, otherV6} {
		frag := Fragment{Key: key, Offset: 0, MoreFragments: true, Payload: make([]byte, 16)}
		if key.Family == IPv4 {
			frag.HeaderLen = 20
		}
		if dg, err := e.Process(frag); err != nil || dg != nil {
			t.Fatalf("isolation feed %+v: %v %v", key, dg, err)
		}
	}
	if st := e.Stats(); st.ActiveQueues != 5 {
		t.Fatalf("expected 5 isolated queues, got %+v", st)
	}
}

// TestHoleListAlgorithms directly checks the ordered hole-list invariants over
// containment, left/right overlap and multi-hole spans.
func TestHoleListAlgorithms(t *testing.T) {
	holes := []hole{{first: 0, last: maxDatagramBytes}}
	holes = fillHoles(holes, 8, 15)
	holes = fillHoles(holes, 24, 31)
	want := []hole{{first: 0, last: 7}, {first: 16, last: 23}, {first: 32, last: maxDatagramBytes}}
	if !holesEqual(holes, want) {
		t.Fatalf("multi-hole state wrong: %+v", holes)
	}
	// Span covering multiple holes and covered regions.
	holes = fillHoles(holes, 0, 39)
	want = []hole{{first: 40, last: maxDatagramBytes}}
	if !holesEqual(holes, want) {
		t.Fatalf("multi-hole span wrong: %+v", holes)
	}
	// Fully contained fill shrinks a single hole on both sides.
	holes = fillHoles([]hole{{first: 0, last: 63}}, 16, 31)
	if !holesEqual(holes, []hole{{first: 0, last: 15}, {first: 32, last: 63}}) {
		t.Fatalf("contained fill wrong: %+v", holes)
	}
	// Final-length trimming removes the trailing open-ended hole correctly.
	trimmed := trimHoles([]hole{{first: 0, last: 7}, {first: 16, last: maxDatagramBytes}}, 24)
	if !holesEqual(trimmed, []hole{{first: 0, last: 7}, {first: 16, last: 23}}) {
		t.Fatalf("trim wrong: %+v", trimmed)
	}
}

func holesEqual(a, b []hole) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

// TestCoveredIntervals checks overlap detection and interval coalescing.
func TestCoveredIntervals(t *testing.T) {
	var covered []interval
	covered = mergeInsert(covered, 8, 16)
	covered = mergeInsert(covered, 24, 32)
	if !intervalsOverlap(covered, 0, 9) || intervalsOverlap(covered, 16, 24) {
		t.Fatalf("overlap detection wrong: %+v", covered)
	}
	covered = mergeInsert(covered, 12, 28)
	want := []interval{{start: 8, end: 32}}
	if len(covered) != 1 || covered[0] != want[0] {
		t.Fatalf("coalescing wrong: %+v", covered)
	}
}

// TestConcurrentProcess exercises the engine under parallel goroutines across
// many independent reassembly keys.
func TestConcurrentProcess(t *testing.T) {
	e := testEngine(PolicyFirstWins)
	done := make(chan struct{})
	for g := 0; g < 8; g++ {
		go func(base uint32) {
			defer func() { done <- struct{}{} }()
			for id := base; id < base+16; id++ {
				key := v4Key(id)
				if _, err := e.Process(Fragment{Key: key, Offset: 0, MoreFragments: true, Payload: make([]byte, 8), HeaderLen: 20}); err != nil {
					t.Errorf("first: %v", err)
					return
				}
				if _, err := e.Process(Fragment{Key: key, Offset: 8, MoreFragments: false, Payload: make([]byte, 8), HeaderLen: 20}); err != nil {
					t.Errorf("final: %v", err)
					return
				}
			}
		}(uint32(g * 100))
	}
	for g := 0; g < 8; g++ {
		<-done
	}
	if st := e.Stats(); st.Completed != 128 || st.ActiveQueues != 0 {
		t.Fatalf("concurrent reassembly mismatch: %+v", st)
	}
}

// TestMaxBoundaryLegalFragment verifies a fragment ending exactly at byte
// 65535 passes, while 65535 payload bytes starting at offset 1 is rejected.
func TestMaxBoundaryLegalFragment(t *testing.T) {
	e := testEngine(PolicyFirstWins)
	// end == 65535 is legal for IPv6 (offset 65520, 15-byte final fragment).
	if dg, err := e.Process(Fragment{Key: v6Key(1), Offset: 65520, MoreFragments: false, Payload: make([]byte, 15)}); err != nil || dg != nil {
		t.Fatalf("boundary fragment: dg=%v err=%v", dg, err)
	}
	// IPv4 header-inclusive bound: payload end 65535 plus 20 header bytes > 65535.
	if _, err := e.Process(Fragment{Key: v4Key(1), Offset: 65520, MoreFragments: false, Payload: make([]byte, 15), HeaderLen: 20}); !errors.Is(err, ErrOffsetOverflow) {
		t.Fatalf("ipv4 inclusive bound: %v", err)
	}
}

// TestMinFragmentSizeDisabled confirms zero disables the minimum-size policy.
func TestMinFragmentSizeDisabled(t *testing.T) {
	e := NewEngine(Config{
		OverlapPolicy:        PolicyFirstWins,
		MaxMemory:            1 << 20,
		MaxFragmentsPerQueue: 32,
		ReassemblyTimeout:    time.Minute,
		MinFragmentSize:      0,
	})
	key := v4Key(3)
	if dg, err := e.Process(Fragment{Key: key, Offset: 0, MoreFragments: true, Payload: make([]byte, 8), HeaderLen: 20}); err != nil || dg != nil {
		t.Fatalf("first: %v %v", dg, err)
	}
	// 4-byte final fragment would normally violate MinFragmentSize.
	dg, err := e.Process(Fragment{Key: key, Offset: 8, MoreFragments: false, Payload: make([]byte, 4), HeaderLen: 20})
	if err != nil || dg == nil || len(dg.Payload) != 12 {
		t.Fatalf("disabled policy should accept small final fragment: dg=%v err=%v", dg, err)
	}
}
