package stream

import (
	"errors"
	"testing"
	"time"
)

func seedStream(t *testing.T, n int) (*Stream, *fakeClock, []ID) {
	t.Helper()
	clk := newFakeClock(1000)
	s := NewStreamWithClock(clk.now)
	ids := make([]ID, 0, n)
	for i := 0; i < n; i++ {
		clk.advance(time.Second)
		id, err := s.XAdd("*", []string{"n", string(rune('0' + i))}, AddOptions{})
		if err != nil {
			t.Fatalf("XAdd %d: %v", i, err)
		}
		ids = append(ids, id)
	}
	return s, clk, ids
}

func TestXReadGroupNewAndHistoryPaths(t *testing.T) {
	s, clk, ids := seedStream(t, 5)
	if err := s.XGroupCreate("g", "0-0", false); err != nil {
		t.Fatalf("XGroupCreate: %v", err)
	}

	// ">" dispatches fresh messages and populates both PELs.
	got, err := s.XReadGroup("g", "c1", ">", ReadGroupOptions{Count: 2})
	if err != nil || len(got) != 2 || got[0].ID != ids[0] || got[1].ID != ids[1] {
		t.Fatalf("first > read = %+v err=%v", entryIDs(got), err)
	}
	summary, err := s.XPendingSummary("g")
	if err != nil || summary.Total != 2 || summary.PerConsumer[0].Count != 2 {
		t.Fatalf("PEL summary = %+v err=%v", summary, err)
	}

	// Deliver the rest through c1 as well so every pending entry has one
	// owner and the history-replay semantics are unambiguous.
	rest, _ := s.XReadGroup("g", "c1", ">", ReadGroupOptions{Count: 10})
	if len(rest) != 3 || rest[0].ID != ids[2] {
		t.Fatalf("second > read = %+v", entryIDs(rest))
	}

	// A concrete start ID replays ONLY the requesting consumer's own PEL,
	// without incrementing delivery counters or resetting idle timers.
	history, err := s.XReadGroup("g", "c1", "0-0", ReadGroupOptions{})
	if err != nil || len(history) != 5 {
		t.Fatalf("c1 history len=%d err=%v, want all 5 owned entries", len(history), err)
	}
	detail, _ := s.XPendingDetail("g", ZeroID, ids[4], 10)
	for _, d := range detail {
		if d.DeliveryCount != 1 {
			t.Fatalf("delivery count changed on history replay: %+v", d)
		}
	}
	// Replaying again still does not change delivery counters.
	if _, err := s.XReadGroup("g", "c1", "0-0", ReadGroupOptions{}); err != nil {
		t.Fatal(err)
	}
	detail, _ = s.XPendingDetail("g", ZeroID, ids[4], 10)
	for _, d := range detail {
		if d.DeliveryCount != 1 {
			t.Fatalf("delivery count changed on repeated history replay: %+v", d)
		}
	}

	// A freshly created consumer has no history of its own.
	history2, _ := s.XReadGroup("g", "c2", "0-0", ReadGroupOptions{})
	if len(history2) != 0 {
		t.Fatalf("new consumer history = %+v, want empty", entryIDs(history2))
	}

	// NOACK deliveries never enter the PEL.
	noack, err := s.XReadGroup("g", "c1", ">", ReadGroupOptions{NoAck: true})
	if err != nil || len(noack) != 0 {
		t.Fatalf("unexpected extra stream entries: %+v err=%v", entryIDs(noack), err)
	}
	clk.advance(time.Second)
	newID, _ := s.XAdd("*", nil, AddOptions{})
	noack, err = s.XReadGroup("g", "c1", ">", ReadGroupOptions{NoAck: true})
	if err != nil || len(noack) != 1 || noack[0].ID != newID {
		t.Fatalf("NOACK read = %+v err=%v", entryIDs(noack), err)
	}
	summary, _ = s.XPendingSummary("g")
	if summary.Total != 5 {
		t.Fatalf("NOACK entry leaked into PEL: total=%d, want 5", summary.Total)
	}

	// Unknown group is a hard error.
	if _, err := s.XReadGroup("nope", "c1", ">", ReadGroupOptions{}); !errors.Is(err, ErrGroupNotFound) {
		t.Fatalf("unknown group err = %v", err)
	}
}

func TestXAckRemovesBothPELs(t *testing.T) {
	s, _, ids := seedStream(t, 3)
	if err := s.XGroupCreate("g", "0-0", false); err != nil {
		t.Fatal(err)
	}
	if _, err := s.XReadGroup("g", "c1", ">", ReadGroupOptions{}); err != nil {
		t.Fatal(err)
	}

	if n, err := s.XAck("g", ids[0], ids[0], mustParseID(t, "999-0")); err != nil || n != 1 {
		t.Fatalf("XAck n=%d err=%v (duplicate and unknown IDs must not count)", n, err)
	}
	summary, _ := s.XPendingSummary("g")
	if summary.Total != 2 {
		t.Fatalf("global PEL total = %d, want 2", summary.Total)
	}
	consumers, _ := s.XInfoConsumers("g")
	for _, c := range consumers {
		if c.Name == "c1" && c.Pending != 2 {
			t.Fatalf("c1 pending = %d, want 2", c.Pending)
		}
	}
	if n, _ := s.XAck("g", ids[1], ids[2]); n != 2 {
		t.Fatalf("XAck remainder n=%d", n)
	}
	summary, _ = s.XPendingSummary("g")
	if summary.Total != 0 || summary.HasRange {
		t.Fatalf("PEL not drained: %+v", summary)
	}
}

func TestXClaimOptionsAndOwnershipTransfer(t *testing.T) {
	s, clk, ids := seedStream(t, 4)
	if err := s.XGroupCreate("g", "0-0", false); err != nil {
		t.Fatal(err)
	}
	if _, err := s.XReadGroup("g", "c1", ">", ReadGroupOptions{}); err != nil {
		t.Fatal(err)
	}

	// Nothing is idle long enough initially.
	res, err := s.XClaim("g", "c2", []ID{ids[0]}, ClaimOptions{MinIdle: time.Minute})
	if err != nil || len(res.IDs) != 0 {
		t.Fatalf("early claim = %+v err=%v", res, err)
	}

	// Advance the clock so the idle threshold is satisfied.
	clk.advance(2 * time.Minute)
	idle := 30 * time.Second
	res, err = s.XClaim("g", "c2", []ID{ids[0], ids[1]}, ClaimOptions{
		MinIdle: time.Minute,
		Idle:    &idle,
	})
	if err != nil || len(res.IDs) != 2 || len(res.Entries) != 2 {
		t.Fatalf("claim = %+v err=%v", res, err)
	}

	d0 := byIDOf(t, s, "g", ids[0])
	if d0.Consumer != "c2" || d0.DeliveryCount != 2 {
		t.Fatalf("ownership/default increment failed: %+v", d0)
	}
	if d0.IdleMs != idle.Milliseconds() {
		t.Fatalf("idle = %d, want %d", d0.IdleMs, idle.Milliseconds())
	}
	// Default path increments the delivery count.
	if d1 := byIDOf(t, s, "g", ids[1]); d1.DeliveryCount != 2 {
		t.Fatalf("delivery count = %d, want 2", d1.DeliveryCount)
	}

	// RETRYCOUNT overrides the counter instead of incrementing it.
	retry := int64(7)
	res, err = s.XClaim("g", "c2", []ID{ids[0]}, ClaimOptions{RetryCount: &retry})
	if err != nil || len(res.IDs) != 1 {
		t.Fatalf("retrycount claim = %+v err=%v", res, err)
	}
	if d0 = byIDOf(t, s, "g", ids[0]); d0.DeliveryCount != 7 {
		t.Fatalf("retry override = %d, want 7", d0.DeliveryCount)
	}

	// JUSTID suppresses payloads.
	res, _ = s.XClaim("g", "c3", []ID{ids[0]}, ClaimOptions{JustID: true})
	if len(res.IDs) != 1 || len(res.Entries) != 0 {
		t.Fatalf("JUSTID claim = %+v", res)
	}

	// IDLE and TIME together are rejected.
	ts := clk.now().UnixMilli()
	_, err = s.XClaim("g", "c3", ids[:1], ClaimOptions{Idle: &idle, Time: &ts})
	if !errors.Is(err, ErrConflict) {
		t.Fatalf("IDLE+TIME err = %v", err)
	}

	// FORCE creates a PEL entry for an ID that was never delivered, as long
	// as the stream entry still exists.
	res, err = s.XClaim("g", "c3", []ID{ids[3]}, ClaimOptions{Force: true})
	if err != nil || len(res.IDs) != 1 {
		t.Fatalf("FORCE claim = %+v err=%v", res, err)
	}
	if d := byIDOf(t, s, "g", ids[3]); d.Consumer != "c3" || d.DeliveryCount != 2 {
		// ids[3] was already claimed by c2 above; FORCE on an existing NPE
		// behaves like a normal claim and increments the counter.
		t.Fatalf("forced existing NPE wrong: %+v", d)
	}
	// FORCE on an ID that was never delivered creates a fresh NPE whose
	// first claim records delivery count 1.
	s2, clk2, ids2 := seedStream(t, 1)
	if err := s2.XGroupCreate("g", "0-0", false); err != nil {
		t.Fatal(err)
	}
	clk2.advance(time.Minute)
	res, err = s2.XClaim("g", "c3", []ID{ids2[0]}, ClaimOptions{Force: true})
	if err != nil || len(res.IDs) != 1 {
		t.Fatalf("FORCE fresh claim = %+v err=%v", res, err)
	}
	if d := byIDOf(t, s2, "g", ids2[0]); d.Consumer != "c3" || d.DeliveryCount != 1 {
		t.Fatalf("fresh forced NPE wrong: %+v", d)
	}
	// FORCE without a backing stream entry is a silent skip.
	ghost := mustParseID(t, "424242-0")
	res, _ = s2.XClaim("g", "c3", []ID{ghost}, ClaimOptions{Force: true})
	if len(res.IDs) != 0 {
		t.Fatalf("FORCE on missing entry should skip, got %+v", res)
	}
}

func byIDOf(t *testing.T, s *Stream, group string, id ID) PendingDetail {
	t.Helper()
	detail, err := s.XPendingDetail(group, id, id, 1)
	if err != nil || len(detail) != 1 {
		t.Fatalf("XPendingDetail %v: %+v %v", id, detail, err)
	}
	return detail[0]
}

func TestXAutoClaimCursorAndGhostCleanup(t *testing.T) {
	s, clk, ids := seedStream(t, 6)
	if err := s.XGroupCreate("g", "0-0", false); err != nil {
		t.Fatal(err)
	}
	if _, err := s.XReadGroup("g", "c1", ">", ReadGroupOptions{}); err != nil {
		t.Fatal(err)
	}

	// Delete two entries while their PEL records remain (ghosts).
	if n, err := s.XDel(ids[1], ids[4]); err != nil || n != 2 {
		t.Fatalf("XDel n=%d err=%v", n, err)
	}
	clk.advance(2 * time.Minute)

	// First scan with a tiny count returns a continuation cursor and never
	// returns ghost payloads; ghosts are purged and reported in Deleted.
	res, err := s.XAutoClaim("g", "c2", "0-0", AutoClaimOptions{Count: 2, MinIdle: time.Minute})
	if err != nil {
		t.Fatalf("XAutoClaim: %v", err)
	}
	if res.NextCursor == ZeroID {
		t.Fatal("expected a non-terminal continuation cursor")
	}
	if len(res.Deleted) != 1 || res.Deleted[0] != ids[1] {
		t.Fatalf("first-scan deleted = %+v, want only %v", res.Deleted, ids[1])
	}

	// Resume with the returned cursor until it reports 0-0.
	var claimed []ID
	claimed = append(claimed, res.IDs...)
	cursor := res.NextCursor.String()
	for cursor != ZeroID.String() {
		res, err = s.XAutoClaim("g", "c2", cursor, AutoClaimOptions{Count: 2, MinIdle: time.Minute})
		if err != nil {
			t.Fatalf("XAutoClaim continue: %v", err)
		}
		claimed = append(claimed, res.IDs...)
		cursor = res.NextCursor.String()
	}

	// The four surviving entries are claimed exactly once; both ghosts were
	// reported exactly once and removed from the global PEL.
	wantClaimed := map[ID]bool{ids[0]: true, ids[2]: true, ids[3]: true, ids[5]: true}
	if len(claimed) != len(wantClaimed) {
		t.Fatalf("claimed count = %d (%v), want %d", len(claimed), claimed, len(wantClaimed))
	}
	for _, id := range claimed {
		if !wantClaimed[id] {
			t.Fatalf("unexpected claimed id %v", id)
		}
	}
	summary, _ := s.XPendingSummary("g")
	if summary.Total != 4 {
		t.Fatalf("global PEL after ghost cleanup = %d, want 4", summary.Total)
	}
	detail, _ := s.XPendingDetail("g", ZeroID, ids[5], 100)
	for _, d := range detail {
		if d.Consumer != "c2" || d.DeliveryCount != 2 {
			t.Fatalf("claimed entry wrong state: %+v", d)
		}
	}
}

func TestXClaimGhostCleanup(t *testing.T) {
	s, clk, ids := seedStream(t, 2)
	if err := s.XGroupCreate("g", "0-0", false); err != nil {
		t.Fatal(err)
	}
	if _, err := s.XReadGroup("g", "c1", ">", ReadGroupOptions{}); err != nil {
		t.Fatal(err)
	}
	if _, err := s.XDel(ids[0]); err != nil {
		t.Fatal(err)
	}
	clk.advance(time.Minute)

	res, err := s.XClaim("g", "c2", ids, ClaimOptions{MinIdle: time.Second})
	if err != nil {
		t.Fatalf("XClaim: %v", err)
	}
	if len(res.IDs) != 1 || res.IDs[0] != ids[1] {
		t.Fatalf("claimed = %+v, want only %v", res.IDs, ids[1])
	}
	if len(res.Deleted) != 1 || res.Deleted[0] != ids[0] {
		t.Fatalf("deleted = %+v, want %v", res.Deleted, ids[0])
	}
	summary, _ := s.XPendingSummary("g")
	if summary.Total != 1 {
		t.Fatalf("PEL total = %d, want 1", summary.Total)
	}
	// The old owner's consumer PEL was purged of the ghost as well.
	consumers, _ := s.XInfoConsumers("g")
	for _, c := range consumers {
		if c.Name == "c1" && c.Pending != 0 {
			t.Fatalf("c1 pending = %d, want 0", c.Pending)
		}
	}
}
