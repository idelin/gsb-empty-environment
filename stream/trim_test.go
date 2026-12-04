package stream

import (
	"testing"
	"time"
)

func TestTrimMaxLenMinIDAndDeletionStats(t *testing.T) {
	clk := newFakeClock(100)
	s := NewStreamWithClock(clk.now)

	var ids []ID
	for i := 0; i < 6; i++ {
		clk.advance(time.Millisecond)
		id, err := s.XAdd("*", []string{"i", string(rune('a' + i))}, AddOptions{})
		if err != nil {
			t.Fatalf("XAdd %d: %v", i, err)
		}
		ids = append(ids, id)
	}
	// ids are 101-0 ... 106-0

	// MAXLEN keeps the newest three.
	removed, err := s.XTrim(MaxLen(3, false))
	if err != nil || removed != 3 || s.Len() != 3 {
		t.Fatalf("MAXLEN trim removed=%d len=%d err=%v", removed, s.Len(), err)
	}
	maxDel, ok := s.MaxDeletedID()
	if !ok || maxDel != ids[2] {
		t.Fatalf("maxDeletedID = %v (%v), want %v", maxDel, ok, ids[2])
	}
	if s.EntriesAdded() != 6 {
		t.Fatalf("entriesAdded = %d, want 6", s.EntriesAdded())
	}

	// MINID trims everything strictly below the threshold.
	removed, err = s.XTrim(MinID(ids[5], false))
	if err != nil || removed != 2 || s.Len() != 1 {
		t.Fatalf("MINID trim removed=%d len=%d err=%v", removed, s.Len(), err)
	}
	maxDel, _ = s.MaxDeletedID()
	if maxDel != ids[4] {
		t.Fatalf("maxDeletedID after MINID = %v, want %v", maxDel, ids[4])
	}

	// XDEL updates maxDeletedID even when deleting an ID out of order.
	clk.advance(time.Millisecond)
	extra, err := s.XAdd("*", nil, AddOptions{})
	if err != nil {
		t.Fatalf("extra XAdd: %v", err)
	}
	n, err := s.XDel(ids[5], extra)
	if err != nil || n != 2 {
		t.Fatalf("XDel n=%d err=%v", n, err)
	}
	maxDel, _ = s.MaxDeletedID()
	if maxDel != extra {
		t.Fatalf("maxDeletedID after XDel = %v, want %v", maxDel, extra)
	}
}

func TestXAddTrimOptionAndApproxLimit(t *testing.T) {
	clk := newFakeClock(10)
	s := NewStreamWithClock(clk.now)

	for i := 0; i < 4; i++ {
		clk.advance(time.Millisecond)
		if _, err := s.XAdd("*", nil, AddOptions{Trim: MaxLen(2, false)}); err != nil {
			t.Fatalf("XAdd trim: %v", err)
		}
	}
	if s.Len() != 2 || s.EntriesAdded() != 4 {
		t.Fatalf("after trimmed XAdd len=%d added=%d", s.Len(), s.EntriesAdded())
	}

	// Approximate trim with LIMIT evicts at most Limit entries per call.
	for i := 0; i < 5; i++ {
		clk.advance(time.Millisecond)
		if _, err := s.XAdd("*", nil, AddOptions{}); err != nil {
			t.Fatalf("XAdd: %v", err)
		}
	}
	before := s.Len()
	removed, err := s.XTrim(MaxLen(0, true).WithLimit(2))
	if err != nil || removed != 2 || s.Len() != before-2 {
		t.Fatalf("approx limited trim removed=%d len=%d err=%v", removed, s.Len(), err)
	}
}

func TestXRangeAndXRevRange(t *testing.T) {
	clk := newFakeClock(1)
	s := NewStreamWithClock(clk.now)
	var ids []ID
	for i := 0; i < 5; i++ {
		clk.advance(time.Millisecond)
		id, _ := s.XAdd("*", nil, AddOptions{})
		ids = append(ids, id)
	}

	got, err := s.XRange(ids[1], ids[3], 0)
	if err != nil || len(got) != 3 {
		t.Fatalf("XRange len=%d err=%v", len(got), err)
	}
	if got[0].ID != ids[1] || got[2].ID != ids[3] {
		t.Fatal("XRange bounds mismatch")
	}

	limited, err := s.XRange(ZeroID, ids[4], 2)
	if err != nil || len(limited) != 2 || limited[0].ID != ids[0] {
		t.Fatalf("XRange count len=%d err=%v", len(limited), err)
	}

	rev, err := s.XRevRange(ids[4], ids[0], 0)
	if err != nil || len(rev) != 5 || rev[0].ID != ids[4] || rev[4].ID != ids[0] {
		t.Fatalf("XRevRange order mismatch: %+v err=%v", entryIDs(rev), err)
	}
}

func TestLagExactAndInvalidatedByTrim(t *testing.T) {
	clk := newFakeClock(100)
	s := NewStreamWithClock(clk.now)
	var ids []ID
	for i := 0; i < 6; i++ {
		clk.advance(time.Millisecond)
		id, _ := s.XAdd("*", nil, AddOptions{})
		ids = append(ids, id)
	}

	// Group starts at 0-0: lag equals every unread entry.
	if err := s.XGroupCreate("g", "0-0", false); err != nil {
		t.Fatalf("XGroupCreate: %v", err)
	}
	if lag, valid, err := s.Lag("g"); err != nil || !valid || lag != 6 {
		t.Fatalf("initial lag = %d valid=%v err=%v, want 6", lag, valid, err)
	}

	// Deliver two entries: lag drops by two.
	if _, err := s.XReadGroup("g", "c1", ">", ReadGroupOptions{Count: 2}); err != nil {
		t.Fatalf("XReadGroup: %v", err)
	}
	if lag, valid, _ := s.Lag("g"); !valid || lag != 4 {
		t.Fatalf("lag after 2 deliveries = %d valid=%v, want 4", lag, valid)
	}

	// NOACK deliveries still count as reads for lag.
	if _, err := s.XReadGroup("g", "c1", ">", ReadGroupOptions{Count: 1, NoAck: true}); err != nil {
		t.Fatalf("XReadGroup NOACK: %v", err)
	}
	if lag, valid, _ := s.Lag("g"); !valid || lag != 3 {
		t.Fatalf("lag after NOACK = %d valid=%v, want 3", lag, valid)
	}

	// ACK one pending entry: lag is unaffected (it counts reads, not acks).
	if n, err := s.XAck("g", ids[0]); err != nil || n != 1 {
		t.Fatalf("XAck n=%d err=%v", n, err)
	}
	if lag, valid, _ := s.Lag("g"); !valid || lag != 3 {
		t.Fatalf("lag after ack = %d valid=%v, want 3", lag, valid)
	}

	// New entries increase lag again.
	clk.advance(time.Millisecond)
	id7, _ := s.XAdd("*", nil, AddOptions{})
	if lag, valid, _ := s.Lag("g"); !valid || lag != 4 {
		t.Fatalf("lag after new entry = %d valid=%v, want 4", lag, valid)
	}

	// Trim entries past the group's last-delivered-id: exact lag is no longer
	// computable and must be reported as invalid (null).
	if _, err := s.XTrim(MinID(id7, false)); err != nil {
		t.Fatalf("XTrim: %v", err)
	}
	if _, valid, _ := s.Lag("g"); valid {
		t.Fatal("lag must be invalid once unread entries were trimmed away")
	}

	// A group created with "$" starts with zero lag.
	if err := s.XGroupCreate("tail", "$", false); err != nil {
		t.Fatalf("XGroupCreate $: %v", err)
	}
	if lag, valid, _ := s.Lag("tail"); !valid || lag != 0 {
		t.Fatalf("dollar group lag = %d valid=%v, want 0", lag, valid)
	}
}
