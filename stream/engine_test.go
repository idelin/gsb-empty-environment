package stream

import (
	"errors"
	"testing"
	"time"
)

func TestEngineEndToEnd(t *testing.T) {
	clk := newFakeClock(100)
	eng := NewEngineWithClock(clk.now)

	// Missing stream without MKSTREAM semantics fails.
	if _, err := eng.XTrim("events", MaxLen(1, false)); !errors.Is(err, ErrStreamNotFound) {
		t.Fatalf("missing stream err = %v", err)
	}

	var ids []ID
	for i := 0; i < 4; i++ {
		clk.advance(time.Second)
		id, err := eng.XAdd("events", "*", []string{"i", string(rune('0' + i))}, AddOptions{
			Trim: MaxLen(3, false),
		})
		if err != nil {
			t.Fatalf("engine XAdd: %v", err)
		}
		ids = append(ids, id)
	}

	s := eng.Stream("events")
	if s == nil || s.Len() != 3 || s.EntriesAdded() != 4 {
		t.Fatalf("engine stream state len=%d added=%d", s.Len(), s.EntriesAdded())
	}

	if err := eng.XGroupCreate("events", "g", "0-0", false); err != nil {
		t.Fatal(err)
	}
	got, err := eng.XReadGroup("events", "g", "c1", ">", ReadGroupOptions{})
	if err != nil || len(got) != 3 {
		t.Fatalf("engine read group = %+v err=%v", entryIDs(got), err)
	}

	clk.advance(time.Minute)
	res, err := eng.XAutoClaim("events", "g", "c2", "0-0", AutoClaimOptions{MinIdle: time.Second})
	if err != nil {
		t.Fatal(err)
	}
	if len(res.IDs) != 3 || res.NextCursor != ZeroID {
		t.Fatalf("engine autoclaim = %+v", res)
	}

	// max-deleted-id equals last-delivered-id here: every trimmed entry had
	// been delivered, so the lag stays exact (entriesAdded - entriesRead).
	lag, valid, err := eng.Lag("events", "g")
	if err != nil || !valid || lag != 1 {
		t.Fatalf("engine lag = %d valid=%v err=%v, want exact 1", lag, valid, err)
	}

	// Add two entries: deliver one so a readable tail remains, leaving the
	// other unread beyond the group cursor.
	first, err := eng.XAdd("events", "*", nil, AddOptions{})
	if err != nil {
		t.Fatal(err)
	}
	clk.advance(time.Second)
	undelivered, err := eng.XAdd("events", "*", nil, AddOptions{})
	if err != nil {
		t.Fatal(err)
	}
	extra, err := eng.XReadGroup("events", "g", "c1", ">", ReadGroupOptions{Count: 1})
	if err != nil || len(extra) != 1 || extra[0].ID != first {
		t.Fatalf("extra read group = %+v err=%v, want %v", extra, err, first)
	}
	// Deleting an entry beyond the group cursor makes max-deleted-id greater
	// than last-delivered-id: the exact lag can no longer be computed.
	if n, err := eng.XDel("events", undelivered); err != nil || n != 1 {
		t.Fatalf("XDel undelivered n=%d err=%v", n, err)
	}
	if _, err := eng.XTrim("events", MinID(undelivered, false)); err != nil {
		t.Fatal(err)
	}
	if _, valid, err := eng.Lag("events", "g"); err != nil || valid {
		t.Fatalf("lag valid=%v err=%v, want null once unread entries are trimmed", valid, err)
	}

	// Ack every entry still pending (the three originals plus the freshly
	// delivered one); IDs of trimmed entries are simply ignored.
	pending, err := eng.XPendingDetail("events", "g", ZeroID, ID{Ms: 1 << 62, Seq: 1 << 62}, 0)
	if err != nil {
		t.Fatal(err)
	}
	pendingIDs := make([]ID, 0, len(pending))
	for _, d := range pending {
		pendingIDs = append(pendingIDs, d.ID)
	}
	if n, err := eng.XAck("events", "g", pendingIDs...); err != nil || n != int64(len(pendingIDs)) {
		t.Fatalf("engine XAck n=%d err=%v (want %d)", n, err, len(pendingIDs))
	}
	groups, err := eng.XInfoGroups("events")
	if err != nil || len(groups) != 1 || groups[0].Pending != 0 {
		t.Fatalf("engine groups = %+v err=%v", groups, err)
	}

	if !eng.DropStream("events") {
		t.Fatal("DropStream returned false for an existing stream")
	}
	if eng.Stream("events") != nil {
		t.Fatal("stream still registered after DropStream")
	}
}

func TestEngineMKStreamAndNoMKStream(t *testing.T) {
	eng := NewEngine()

	if err := eng.XGroupCreate("s", "g", "$", true); err != nil {
		t.Fatalf("MKSTREAM group create: %v", err)
	}
	if eng.Stream("s") == nil {
		t.Fatal("MKSTREAM did not create the stream")
	}

	_, err := eng.XAdd("other", "*", nil, AddOptions{NoMKStream: true})
	if !errors.Is(err, ErrStreamNotFound) || eng.Stream("other") != nil {
		t.Fatalf("NOMKSTREAM err=%v stream=%v, want ErrStreamNotFound and no stream", err, eng.Stream("other"))
	}
}

func TestGroupLifecycleErrors(t *testing.T) {
	s := NewStream()
	if _, err := s.XAdd("1-0", nil, AddOptions{}); err != nil {
		t.Fatal(err)
	}
	if err := s.XGroupCreate("g", "0-0", false); err != nil {
		t.Fatal(err)
	}
	if err := s.XGroupCreate("g", "0-0", false); !errors.Is(err, ErrGroupExists) {
		t.Fatalf("duplicate group err = %v", err)
	}
	if _, err := s.XGroupDelConsumer("g", "ghost"); !errors.Is(err, ErrConsumerNotFound) {
		t.Fatalf("missing consumer err = %v", err)
	}
	if err := s.XDestroyGroup("g"); err != nil {
		t.Fatal(err)
	}
	if err := s.XDestroyGroup("g"); !errors.Is(err, ErrGroupNotFound) {
		t.Fatalf("missing group err = %v", err)
	}

	// Group creation on an empty stream without MKSTREAM fails.
	empty := NewStream()
	if err := empty.XGroupCreate("g", "0-0", false); !errors.Is(err, ErrStreamNotFound) {
		t.Fatalf("empty stream group err = %v", err)
	}
}

func TestEngineFacadeWrappers(t *testing.T) {
	eng := NewEngine()
	id1, err := eng.XAdd("s", "1-0", []string{"a", "1"}, AddOptions{})
	if err != nil {
		t.Fatal(err)
	}
	id2, err := eng.XAdd("s", "2-0", []string{"b", "2"}, AddOptions{})
	if err != nil {
		t.Fatal(err)
	}

	if got := eng.CreateStream("s"); got != eng.Stream("s") {
		t.Fatal("CreateStream must be idempotent")
	}

	rng, err := eng.XRange("s", id1, id2, 0)
	if err != nil || len(rng) != 2 {
		t.Fatalf("XRange = %+v err=%v", rng, err)
	}
	rev, err := eng.XRevRange("s", id2, id1, 0)
	if err != nil || len(rev) != 2 || rev[0].ID != id2 {
		t.Fatalf("XRevRange = %+v err=%v", rev, err)
	}

	if err := eng.XGroupCreate("s", "g", "0-0", false); err != nil {
		t.Fatal(err)
	}
	if _, err := eng.XReadGroup("s", "g", "c1", ">", ReadGroupOptions{}); err != nil {
		t.Fatal(err)
	}

	summary, err := eng.XPendingSummary("s", "g")
	if err != nil || summary.Total != 2 {
		t.Fatalf("XPendingSummary = %+v err=%v", summary, err)
	}
	detail, err := eng.XPendingDetail("s", "g", id1, id2, 10)
	if err != nil || len(detail) != 2 {
		t.Fatalf("XPendingDetail = %+v err=%v", detail, err)
	}
	if got, err := eng.XInfoConsumers("s", "g"); err != nil || len(got) != 1 {
		t.Fatalf("XInfoConsumers = %+v err=%v", got, err)
	}
	if got, err := eng.XInfoGroups("s"); err != nil || len(got) != 1 {
		t.Fatalf("XInfoGroups = %+v err=%v", got, err)
	}

	claim, err := eng.XClaim("s", "g", "c2", []ID{id1}, ClaimOptions{})
	if err != nil || len(claim.IDs) != 1 {
		t.Fatalf("XClaim = %+v err=%v", claim, err)
	}
	auto, err := eng.XAutoClaim("s", "g", "c3", "0-0", AutoClaimOptions{})
	if err != nil || len(auto.IDs) != 2 {
		t.Fatalf("XAutoClaim = %+v err=%v", auto, err)
	}

	if n, err := eng.XGroupDelConsumer("s", "g", "c1"); err != nil || n != 0 {
		t.Fatalf("XGroupDelConsumer n=%d err=%v", n, err)
	}
	if err := eng.XDestroyGroup("s", "g"); err != nil {
		t.Fatalf("XDestroyGroup: %v", err)
	}
	if err := eng.XDestroyGroup("s", "g"); !errors.Is(err, ErrGroupNotFound) {
		t.Fatalf("repeat destroy err = %v", err)
	}

	if n, err := eng.XDel("s", id2); err != nil || n != 1 {
		t.Fatalf("XDel n=%d err=%v", n, err)
	}
}
