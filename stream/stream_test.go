package stream

import (
	"errors"
	"sync"
	"testing"
	"time"
)

// fakeClock is a manually advanced millisecond clock used to make ID
// generation and idle timers deterministic, including clock rollback.
type fakeClock struct {
	mu sync.Mutex
	ms int64
}

func newFakeClock(ms int64) *fakeClock {
	return &fakeClock{ms: ms}
}

func (c *fakeClock) now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return time.UnixMilli(c.ms)
}

func (c *fakeClock) advance(d time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.ms += d.Milliseconds()
}

func (c *fakeClock) set(ms int64) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.ms = ms
}

func mustParseID(t *testing.T, s string) ID {
	t.Helper()
	id, err := ParseID(s)
	if err != nil {
		t.Fatalf("ParseID(%q): %v", s, err)
	}
	return id
}

func entryIDs(entries []Entry) []ID {
	ids := make([]ID, len(entries))
	for i, e := range entries {
		ids[i] = e.ID
	}
	return ids
}

func TestParseID(t *testing.T) {
	if got, err := ParseID("1526919030474-55"); err != nil || got != (ID{Ms: 1526919030474, Seq: 55}) {
		t.Fatalf("ParseID full = %+v, %v", got, err)
	}
	for _, bad := range []string{"", "abc", "1-", "-1", "1-x", "-1-2", "1--2"} {
		if _, err := ParseID(bad); !errors.Is(err, ErrInvalidID) {
			t.Fatalf("ParseID(%q) err = %v, want ErrInvalidID", bad, err)
		}
	}

	a := ID{Ms: 1, Seq: 2}
	b := ID{Ms: 1, Seq: 3}
	c := ID{Ms: 2, Seq: 0}
	if !a.Less(b) || !b.Less(c) || a.Compare(a) != 0 || a.String() != "1-2" {
		t.Fatal("ID ordering/string mismatch")
	}

	if _, err := ParseAddID("nope"); !errors.Is(err, ErrInvalidID) {
		t.Fatalf("ParseAddID err = %v", err)
	}
}

func TestXAddExplicitAndPartialIDs(t *testing.T) {
	clk := newFakeClock(1000)
	s := NewStreamWithClock(clk.now)

	// Explicit 0-0 is legal on an empty stream.
	id, err := s.XAdd("0-0", []string{"a", "1"}, AddOptions{})
	if err != nil || id != ZeroID {
		t.Fatalf("explicit 0-0: id=%v err=%v", id, err)
	}

	// Explicit IDs must be strictly greater than the top ID.
	if _, err := s.XAdd("0-0", nil, AddOptions{}); !errors.Is(err, ErrIDNotGreater) {
		t.Fatalf("duplicate explicit ID err = %v, want ErrIDNotGreater", err)
	}

	// Fully explicit high ID works and becomes the new top.
	id, err = s.XAdd("2000-9", nil, AddOptions{})
	if err != nil || id != (ID{Ms: 2000, Seq: 9}) {
		t.Fatalf("explicit high = %v, want 2000-9, %v", id, err)
	}
}

func TestXAddPartialIDSequence(t *testing.T) {
	// Partial "<ms>-*" derives the sequence from the greatest existing entry
	// at that millisecond, independently of last-generated-id.
	s := NewStream()

	id, err := s.XAdd("5-*", nil, AddOptions{})
	if err != nil || id != (ID{Ms: 5, Seq: 0}) {
		t.Fatalf("first partial = %v, want 5-0, %v", id, err)
	}
	id, err = s.XAdd("5-*", nil, AddOptions{})
	if err != nil || id != (ID{Ms: 5, Seq: 1}) {
		t.Fatalf("second partial = %v, want 5-1, %v", id, err)
	}

	// An explicit entry at a higher ms does not change the ms-5 cursor.
	if _, err := s.XAdd("9-9", nil, AddOptions{}); err != nil {
		t.Fatalf("explicit high: %v", err)
	}
	id, err = s.XAdd("5-*", nil, AddOptions{})
	if err == nil {
		t.Fatalf("5-* below top ID unexpectedly succeeded as %v", id)
	}

	// A genuinely fresh millisecond (one never used by any entry) starts at
	// seq 0 even though the top ID is far above.
	id, err = s.XAdd("1000000-*", nil, AddOptions{})
	if err != nil || id != (ID{Ms: 1000000, Seq: 0}) {
		t.Fatalf("fresh-ms partial = %v, want 1000000-0, %v", id, err)
	}

	// A partial ID below the top ID is rejected.
	if _, err := s.XAdd("1-*", nil, AddOptions{}); !errors.Is(err, ErrIDNotGreater) {
		t.Fatalf("stale partial ID err = %v", err)
	}
}

func TestXAddAutoIDAndClockRollback(t *testing.T) {
	clk := newFakeClock(1000)
	s := NewStreamWithClock(clk.now)

	first, err := s.XAdd("*", []string{"k", "v"}, AddOptions{})
	if err != nil || first != (ID{Ms: 1000, Seq: 0}) {
		t.Fatalf("first auto = %v, %v", first, err)
	}

	// Same millisecond: only the sequence advances.
	second, err := s.XAdd("*", nil, AddOptions{})
	if err != nil || second != (ID{Ms: 1000, Seq: 1}) {
		t.Fatalf("same ms auto = %v, %v", second, err)
	}

	// Clock moves forward: new millisecond, seq resets to 0.
	clk.advance(5 * time.Second)
	third, err := s.XAdd("*", nil, AddOptions{})
	if err != nil || third != (ID{Ms: 6000, Seq: 0}) {
		t.Fatalf("forward auto = %v, %v", third, err)
	}

	// Clock rolls backwards past the last-generated ms. The new ID must stay
	// strictly greater: the ms is pinned to the last-generated ms and only
	// the seq is incremented (never going backwards).
	clk.set(500)
	fourth, err := s.XAdd("*", nil, AddOptions{})
	if err != nil {
		t.Fatalf("rollback XAdd: %v", err)
	}
	want := ID{Ms: 6000, Seq: 1}
	if fourth != want {
		t.Fatalf("rollback ID = %v, want %v (ms must not regress)", fourth, want)
	}

	// Even after rollback the generated ID is strictly monotonic across all
	// inserts.
	ids := entryIDs(mustAll(t, s))
	for i := 1; i < len(ids); i++ {
		if !ids[i-1].Less(ids[i]) {
			t.Fatalf("non-monotonic IDs at %d: %v !< %v", i, ids[i-1], ids[i])
		}
	}
	if s.entriesAdded != 4 {
		t.Fatalf("entriesAdded = %d, want 4", s.entriesAdded)
	}
}

func mustAll(t *testing.T, s *Stream) []Entry {
	t.Helper()
	entries, err := s.XRange(ZeroID, ID{Ms: 1 << 62, Seq: 1 << 62}, 0)
	if err != nil {
		t.Fatalf("XRange: %v", err)
	}
	return entries
}
