package stream

import (
	"reflect"
	"testing"
	"time"
)

func newTestOperator(t *testing.T, mode CheckpointMode, store CheckpointStore) (*Operator, *SliceOutput) {
	t.Helper()
	op, err := NewOperator(Config{
		Name:            "agg",
		Channels:        []string{"a", "b", "c"},
		Mode:            mode,
		WindowSize:      100,
		AllowedLateness: 50,
		IdleTimeout:     10 * time.Second,
		Aggregator:      SumAggregator{},
		Store:           store,
		Clock:           NewManualClock(time.Unix(0, 0)),
	})
	if err != nil {
		t.Fatalf("NewOperator: %v", err)
	}
	return op, op.Output().(*SliceOutput)
}

func windowEntries(entries []LogEntry) []WindowResult {
	var out []WindowResult
	for _, e := range entries {
		if e.Kind == LogWindow {
			out = append(out, e.Window)
		}
	}
	return out
}

func lateRecords(entries []LogEntry) []Record {
	var out []Record
	for _, e := range entries {
		if e.Kind == LogLate {
			out = append(out, e.Late)
		}
	}
	return out
}

func barrierIDs(entries []LogEntry) []int64 {
	var out []int64
	for _, e := range entries {
		if e.Kind == LogBarrier {
			out = append(out, e.BarrierID)
		}
	}
	return out
}

func TestGlobalWatermarkIsMinOfChannels(t *testing.T) {
	op, out := newTestOperator(t, AlignedMode, NewMemoryCheckpointStore())

	if err := op.PushWatermark("a", 100); err != nil {
		t.Fatal(err)
	}
	// Channels b and c still hold MinWatermark, so the global minimum is pinned.
	if got := op.GlobalWatermark(); got != MinWatermark {
		t.Fatalf("global watermark pinned by quiet channels: got %d", got)
	}
	if err := op.PushWatermark("b", 60); err != nil {
		t.Fatal(err)
	}
	if got := op.GlobalWatermark(); got != MinWatermark {
		t.Fatalf("global watermark still pinned by c: got %d", got)
	}
	if err := op.PushWatermark("c", 200); err != nil {
		t.Fatal(err)
	}
	if got := op.GlobalWatermark(); got != 60 {
		t.Fatalf("global watermark stays min: got %d want 60", got)
	}
	if err := op.PushWatermark("b", 150); err != nil {
		t.Fatal(err)
	}
	if got := op.GlobalWatermark(); got != 100 {
		t.Fatalf("global watermark advances: got %d want 100", got)
	}
	// Backwards watermarks on a channel are ignored.
	if err := op.PushWatermark("b", 90); err != nil {
		t.Fatal(err)
	}
	if got := op.GlobalWatermark(); got != 100 {
		t.Fatalf("global watermark must not regress: got %d want 100", got)
	}
	wmEntries := 0
	for _, e := range out.Entries() {
		if e.Kind == LogWatermark {
			wmEntries++
		}
	}
	if wmEntries != 2 {
		t.Fatalf("watermark emissions: got %d want 2", wmEntries)
	}
}

func TestIdleSourceReleasesGlobalWatermark(t *testing.T) {
	op, out := newTestOperator(t, AlignedMode, NewMemoryCheckpointStore())
	clock := op.cfg.Clock.(*ManualClock)

	// All channels start active and observe a watermark.
	must(t, op.PushWatermark("a", 100))
	must(t, op.PushWatermark("b", 80))
	must(t, op.PushWatermark("c", 90))
	if got := op.GlobalWatermark(); got != 80 {
		t.Fatalf("initial min: got %d want 80", got)
	}

	// c goes silent; a and b keep emitting inside the timeout window.
	clock.Advance(5 * time.Second)
	must(t, op.PushWatermark("a", 105))
	must(t, op.PushWatermark("b", 85))

	// At t=10 only c (quiet since t=0) has crossed the 10s timeout.
	clock.Advance(5 * time.Second)
	op.CheckIdle()
	idleC, err := op.IsIdle("c")
	if err != nil {
		t.Fatal(err)
	}
	if !idleC {
		t.Fatal("channel c should be idle")
	}
	idleA, _ := op.IsIdle("a")
	idleB, _ := op.IsIdle("b")
	if idleA || idleB {
		t.Fatal("a and b must remain active")
	}
	if got := op.GlobalWatermark(); got != 85 {
		t.Fatalf("idle c releases global min to b: got %d want 85", got)
	}

	// b advances; the global minimum over active channels follows it.
	clock.Advance(5 * time.Second)
	must(t, op.PushWatermark("b", 95))
	if got := op.GlobalWatermark(); got != 95 {
		t.Fatalf("global min follows active b: got %d want 95", got)
	}

	// Activity on c reactivates it and re-pins the watermark.
	must(t, op.PushWatermark("c", 92))
	idleC, _ = op.IsIdle("c")
	if idleC {
		t.Fatal("channel c should be active again")
	}
	if got := op.GlobalWatermark(); got != 92 {
		t.Fatalf("reactivated channel joins min again: got %d want 92", got)
	}

	var idleEvents []LogEntry
	for _, e := range out.Entries() {
		if e.Kind == LogIdle {
			idleEvents = append(idleEvents, e)
		}
	}
	if len(idleEvents) != 2 || !idleEvents[0].Idle || idleEvents[1].Idle {
		t.Fatalf("idle transition events mismatch: %+v", idleEvents)
	}
}

func TestAlignedBarrierBuffersAndDrainsInArrivalOrder(t *testing.T) {
	store := NewMemoryCheckpointStore()
	op, out := newTestOperator(t, AlignedMode, store)

	must(t, op.PushRecord("a", Record{Key: "k", Timestamp: 10, Value: 1}))
	must(t, op.PushBarrier("a", 1))
	blocked, _ := op.Blocked("a")
	if !blocked {
		t.Fatal("channel a should block at barrier")
	}
	// Post-barrier records are buffered, not processed.
	must(t, op.PushRecord("a", Record{Key: "k", Timestamp: 20, Value: 2}))
	must(t, op.PushWatermark("a", 30))
	if got := op.GlobalWatermark(); got != MinWatermark {
		t.Fatalf("buffered watermark must not advance global WM: got %d", got)
	}

	must(t, op.PushBarrier("b", 1))
	must(t, op.PushRecord("b", Record{Key: "k", Timestamp: 11, Value: 4}))
	must(t, op.PushBarrier("c", 1)) // alignment completes here

	if ids := barrierIDs(out.Entries()); !reflect.DeepEqual(ids, []int64{1}) {
		t.Fatalf("aligned barrier broadcast once: %v", ids)
	}
	if blocked, _ := op.Blocked("a"); blocked {
		t.Fatal("channels should be unblocked after alignment")
	}
	must(t, op.PushWatermark("b", 40))
	must(t, op.PushWatermark("c", 50))
	if got := op.GlobalWatermark(); got != 30 {
		t.Fatalf("drained watermark advances global WM: got %d want 30", got)
	}
	snap, err := store.Latest()
	if err != nil {
		t.Fatal(err)
	}
	if snap.Mode != AlignedMode || len(snap.Channels) != 3 {
		t.Fatalf("snapshot shape mismatch: %+v", snap)
	}
	if snap.Pending != nil {
		t.Fatal("aligned snapshot must not carry pending overflow state")
	}
	// Channel a processed one record before its barrier; the post-barrier
	// record and watermark stay out of the aligned committed offsets.
	for _, cs := range snap.Channels {
		if cs.Name == "a" && cs.CommittedOffset != 1 {
			t.Fatalf("channel a committed offset: got %d want 1", cs.CommittedOffset)
		}
		if cs.Name == "b" && cs.CommittedOffset != 0 {
			t.Fatalf("channel b committed offset: got %d want 0", cs.CommittedOffset)
		}
	}
}

func TestUnalignedBarrierIncludesOverflowBuffers(t *testing.T) {
	store := NewMemoryCheckpointStore()
	op, out := newTestOperator(t, UnalignedMode, store)

	must(t, op.PushBarrier("a", 7))
	if ids := barrierIDs(out.Entries()); !reflect.DeepEqual(ids, []int64{7}) {
		t.Fatalf("unaligned barrier forwards immediately: %v", ids)
	}
	must(t, op.PushRecord("a", Record{Key: "k", Timestamp: 5, Value: 9}))
	must(t, op.PushBarrier("b", 7))
	must(t, op.PushBarrier("c", 7))

	snap, err := store.Latest()
	if err != nil {
		t.Fatal(err)
	}
	if snap.Pending == nil {
		t.Fatal("unaligned snapshot must carry pending buffers")
	}
	buf := snap.Pending.Buffers["a"]
	if len(buf) != 1 || !buf[0].IsRecord() || buf[0].Record.Value != 9 {
		t.Fatalf("overflow buffer not snapshotted: %+v", buf)
	}
	// The buffered record is replayed on drain and lands in state.
	must(t, op.PushWatermark("a", 100))
	must(t, op.PushWatermark("b", 100))
	must(t, op.PushWatermark("c", 100))
	results := windowEntries(out.Entries())
	if len(results) != 1 || results[0].Value != 9 {
		t.Fatalf("buffered record should aggregate after drain: %+v", results)
	}
}

func TestWindowFiringCorrectionAndSideOutput(t *testing.T) {
	op, out := newTestOperator(t, AlignedMode, NewMemoryCheckpointStore())

	must(t, op.PushRecord("a", Record{Key: "k", Timestamp: 10, Value: 1}))
	must(t, op.PushRecord("b", Record{Key: "k", Timestamp: 20, Value: 2}))
	// Watermark 100 fires window [0,100) with sum 3.
	must(t, op.PushWatermark("a", 100))
	must(t, op.PushWatermark("b", 100))
	must(t, op.PushWatermark("c", 100))

	results := windowEntries(out.Entries())
	if len(results) != 1 || results[0].Value != 3 || results[0].Corrected {
		t.Fatalf("initial firing mismatch: %+v", results)
	}

	// Late but within allowedLateness (end 100 + 50 = 150): correction.
	must(t, op.PushRecord("a", Record{Key: "k", Timestamp: 15, Value: 10}))
	results = windowEntries(out.Entries())
	if len(results) != 2 || !results[1].Corrected || results[1].Value != 13 {
		t.Fatalf("incremental correction mismatch: %+v", results)
	}

	// Watermark 150 purges the window; later records go to side output.
	must(t, op.PushWatermark("a", 150))
	must(t, op.PushWatermark("b", 150))
	must(t, op.PushWatermark("c", 150))
	must(t, op.PushRecord("a", Record{Key: "k", Timestamp: 16, Value: 100}))
	late := lateRecords(out.Entries())
	if len(late) != 1 || late[0].Value != 100 {
		t.Fatalf("late side output mismatch: %+v", late)
	}
	results = windowEntries(out.Entries())
	if len(results) != 2 {
		t.Fatalf("purged window must not correct again: %+v", results)
	}
}

func TestUnknownChannelAndOverlappingBarriers(t *testing.T) {
	op, _ := newTestOperator(t, AlignedMode, NewMemoryCheckpointStore())
	if err := op.PushRecord("zzz", Record{}); err == nil {
		t.Fatal("expected unknown channel error")
	}
	must(t, op.PushBarrier("a", 1))
	if err := op.PushBarrier("a", 2); err == nil {
		t.Fatal("expected overlapping barrier error")
	}
}

func TestFileStoreRoundTrip(t *testing.T) {
	dir := t.TempDir()
	store := NewFileCheckpointStore(dir)
	op, _ := newTestOperator(t, AlignedMode, store)
	must(t, op.PushRecord("a", Record{Key: "k", Timestamp: 1, Value: 5}))
	must(t, op.PushBarrier("a", 1))
	must(t, op.PushBarrier("b", 1))
	must(t, op.PushBarrier("c", 1))

	ids, err := store.List()
	if err != nil || !reflect.DeepEqual(ids, []int64{1}) {
		t.Fatalf("list checkpoints: %v %v", ids, err)
	}
	loaded, err := store.Load(1)
	if err != nil {
		t.Fatal(err)
	}
	if loaded.GlobalWatermark != MinWatermark || len(loaded.State) == 0 {
		t.Fatalf("loaded snapshot mismatch: %+v", loaded)
	}
	if err := store.Delete(1); err != nil {
		t.Fatal(err)
	}
	if _, err := store.Latest(); err == nil {
		t.Fatal("expected empty store error after delete")
	}
}

func must(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatal(err)
	}
}
