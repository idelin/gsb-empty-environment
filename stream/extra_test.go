package stream

import (
	"errors"
	"testing"
	"time"
)

func TestGroupStartAtExplicitIDLag(t *testing.T) {
	clk := newFakeClock(10)
	s := NewStreamWithClock(clk.now)
	var ids []ID
	for i := 0; i < 5; i++ {
		clk.advance(time.Second)
		id, _ := s.XAdd("*", nil, AddOptions{})
		ids = append(ids, id)
	}

	// Group starts at the third entry: the two older ones count as read, so
	// the initial lag is 3.
	if err := s.XGroupCreate("g", ids[2].String(), false); err != nil {
		t.Fatal(err)
	}
	if lag, valid, err := s.Lag("g"); err != nil || !valid || lag != 3 {
		t.Fatalf("initial lag = %d valid=%v err=%v, want 3", lag, valid, err)
	}
	got, err := s.XReadGroup("g", "c", ">", ReadGroupOptions{Count: 2})
	if err != nil || len(got) != 2 || got[0].ID != ids[2] {
		t.Fatalf("first group read = %+v err=%v", entryIDs(got), err)
	}
	if lag, valid, _ := s.Lag("g"); !valid || lag != 1 {
		t.Fatalf("lag after 2 reads = %d valid=%v, want 1", lag, valid)
	}
}

func TestXClaimTimeOption(t *testing.T) {
	s, clk, ids := seedStream(t, 2)
	if err := s.XGroupCreate("g", "0-0", false); err != nil {
		t.Fatal(err)
	}
	if _, err := s.XReadGroup("g", "c1", ">", ReadGroupOptions{}); err != nil {
		t.Fatal(err)
	}
	clk.advance(time.Minute)

	fixed := int64(123456789)
	res, err := s.XClaim("g", "c2", ids[:1], ClaimOptions{Time: &fixed})
	if err != nil || len(res.IDs) != 1 {
		t.Fatalf("TIME claim = %+v err=%v", res, err)
	}
	d := byIDOf(t, s, "g", ids[0])
	wantIdle := clk.now().UnixMilli() - fixed
	if d.IdleMs != wantIdle {
		t.Fatalf("idle = %d, want %d", d.IdleMs, wantIdle)
	}
}

func TestAutoClaimBareMillisecondCursor(t *testing.T) {
	id, err := parseCursorID("1000")
	if err != nil || id != (ID{Ms: 1000, Seq: 0}) {
		t.Fatalf("bare cursor = %v err=%v", id, err)
	}
	id, err = parseCursorID("1000-5")
	if err != nil || id != (ID{Ms: 1000, Seq: 5}) {
		t.Fatalf("full cursor = %v err=%v", id, err)
	}
	if _, err := parseCursorID("garbage"); !errors.Is(err, ErrInvalidID) {
		t.Fatalf("bad cursor err = %v", err)
	}
}

func TestMinIDTrimGhostCleanup(t *testing.T) {
	s, clk, ids := seedStream(t, 4)
	if err := s.XGroupCreate("g", "0-0", false); err != nil {
		t.Fatal(err)
	}
	if _, err := s.XReadGroup("g", "c1", ">", ReadGroupOptions{}); err != nil {
		t.Fatal(err)
	}
	// MINID trim turns the first two entries into ghosts.
	if n, err := s.XTrim(MinID(ids[2], false)); err != nil || n != 2 {
		t.Fatalf("MINID trim n=%d err=%v", n, err)
	}
	clk.advance(time.Minute)
	res, err := s.XAutoClaim("g", "c2", "0", AutoClaimOptions{MinIdle: time.Second, JustID: true})
	if err != nil {
		t.Fatal(err)
	}
	if len(res.Entries) != 0 {
		t.Fatalf("JUSTID must omit payloads, got %d", len(res.Entries))
	}
	if len(res.Deleted) != 2 || res.Deleted[0] != ids[0] || res.Deleted[1] != ids[1] {
		t.Fatalf("deleted ghosts = %+v, want %v,%v", res.Deleted, ids[0], ids[1])
	}
	if len(res.IDs) != 2 {
		t.Fatalf("claimed = %+v, want the two surviving entries", res.IDs)
	}
	summary, _ := s.XPendingSummary("g")
	if summary.Total != 2 {
		t.Fatalf("PEL total = %d, want 2", summary.Total)
	}
}

func TestDefaultClockEngineSmoke(t *testing.T) {
	eng := NewEngine()
	id, err := eng.XAdd("s", "*", []string{"k", "v"}, AddOptions{})
	if err != nil || id.Ms <= 0 {
		t.Fatalf("default-clock XAdd id=%v err=%v", id, err)
	}
	if got := eng.StreamNames(); len(got) != 1 || got[0] != "s" {
		t.Fatalf("StreamNames = %v", got)
	}
	if !eng.DropStream("s") || eng.DropStream("s") {
		t.Fatal("DropStream idempotency mismatch")
	}
}
