package stream

import (
	"errors"
	"testing"
)

func TestConfigValidation(t *testing.T) {
	base := Config{
		Name:       "x",
		Channels:   []string{"a"},
		WindowSize: 10,
		Aggregator: SumAggregator{},
	}
	cases := []Config{
		{Name: "no-channels", WindowSize: 10, Aggregator: SumAggregator{}},
		{Name: "bad-window", Channels: []string{"a"}, WindowSize: 0, Aggregator: SumAggregator{}},
		{Name: "no-agg", Channels: []string{"a"}, WindowSize: 10},
		{Name: "empty-channel", Channels: []string{""}, WindowSize: 10, Aggregator: SumAggregator{}},
		{Name: "dup-channel", Channels: []string{"a", "a"}, WindowSize: 10, Aggregator: SumAggregator{}},
	}
	for _, cfg := range cases {
		if _, err := NewOperator(cfg); err == nil {
			t.Fatalf("expected validation error for %+v", cfg)
		}
	}
	if _, err := NewOperator(base); err != nil {
		t.Fatalf("valid config rejected: %v", err)
	}
}

func TestMemoryStoreDeleteMissing(t *testing.T) {
	store := NewMemoryCheckpointStore()
	if err := store.Delete(99); !errors.Is(err, ErrCheckpointNotFound) {
		t.Fatalf("missing delete: %v", err)
	}
	if _, err := store.Load(99); !errors.Is(err, ErrCheckpointNotFound) {
		t.Fatalf("missing load: %v", err)
	}
	if _, err := store.Latest(); !errors.Is(err, ErrCheckpointNotFound) {
		t.Fatalf("empty latest: %v", err)
	}
	if ids, err := store.List(); err != nil || len(ids) != 0 {
		t.Fatalf("empty list: %v %v", ids, err)
	}
}

func TestPendingCheckpointAndAccessors(t *testing.T) {
	store := NewMemoryCheckpointStore()
	op, _ := newTestOperator(t, AlignedMode, store)
	if _, ok := op.PendingCheckpoint(); ok {
		t.Fatal("no pending checkpoint expected")
	}
	if op.Name() != "agg" {
		t.Fatalf("name: %s", op.Name())
	}
	if _, err := op.ChannelWatermark("nope"); !errors.Is(err, ErrUnknownChannel) {
		t.Fatalf("channel watermark error: %v", err)
	}

	must(t, op.PushBarrier("a", 1))
	must(t, op.PushBarrier("b", 1))
	must(t, op.PushBarrier("c", 1))
	id, ok := op.PendingCheckpoint()
	if !ok || id != 1 {
		t.Fatalf("pending checkpoint: id=%d ok=%v", id, ok)
	}
	if err := op.WaitPending(); err != nil {
		t.Fatal(err)
	}
	wm, err := op.ChannelWatermark("a")
	if err != nil || wm != MinWatermark {
		t.Fatalf("channel watermark: %d %v", wm, err)
	}
}

func TestSourceAccessors(t *testing.T) {
	src := NewSource("a")
	if src.Name() != "a" || src.Offset() != 0 {
		t.Fatal("source init mismatch")
	}
	op, _ := newTestOperator(t, AlignedMode, NewMemoryCheckpointStore())
	if err := src.EmitRecord(op, Record{Key: "k", Timestamp: 1, Value: 1}); err != nil {
		t.Fatal(err)
	}
	if err := src.EmitWatermark(op, 5); err != nil {
		t.Fatal(err)
	}
	if src.Offset() != 2 {
		t.Fatalf("offset: %d", src.Offset())
	}
	src.Reset()
	if src.Offset() != 0 {
		t.Fatal("reset failed")
	}
	src.SeekOffset(7)
	if src.Offset() != 7 {
		t.Fatal("seek failed")
	}
	if err := src.EmitBarrier(op, 3); err != nil {
		t.Fatal(err)
	}
	if src.Offset() != 7 {
		t.Fatal("barrier must not move the source offset")
	}
}

func TestUnalignedRestoreReplaysOverflow(t *testing.T) {
	store := NewMemoryCheckpointStore()
	op, _ := newTestOperator(t, UnalignedMode, store)
	must(t, op.PushBarrier("a", 1))
	must(t, op.PushRecord("a", Record{Key: "k", Timestamp: 5, Value: 9}))
	must(t, op.PushBarrier("b", 1))
	must(t, op.PushBarrier("c", 1))

	snap, err := store.Latest()
	if err != nil {
		t.Fatal(err)
	}
	fresh, _ := newTestOperator(t, UnalignedMode, NewMemoryCheckpointStore())
	if err := fresh.Restore(snap); err != nil {
		t.Fatal(err)
	}
	got := resultTable(fresh.Windows())
	if got["k|0"] != 9 {
		t.Fatalf("overflow replay mismatch: %v", got)
	}
}
