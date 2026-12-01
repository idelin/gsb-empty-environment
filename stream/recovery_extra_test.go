package stream

import (
	"reflect"
	"testing"
	"time"
)

// TestRecovery_MultipleCrashes crashes twice and restores each time from
// the latest durable checkpoint, then compares the materialized state with
// the fault-free run.
func TestRecovery_MultipleCrashes(t *testing.T) {
	for _, mode := range []CheckpointMode{AlignedMode, UnalignedMode} {
		t.Run(mode.String(), func(t *testing.T) {
			baseline := runFaultFree(t, mode)
			store := NewMemoryCheckpointStore()
			out := &SliceOutput{}
			d := newDriver(t, mode, store, out)
			script := replayScript()
			ordinals := channelOrdinals(script)

			crashMarkers := []int{}
			for i, s := range script {
				if s.crash {
					crashMarkers = append(crashMarkers, i)
				}
			}
			// Inject a second synthetic crash right before the final
			// checkpoint so two distinct recovery cycles occur.
			secondCrash := len(script) - 2
			crashMarkers = append(crashMarkers, secondCrash)

			next := 0
			for _, crashAt := range crashMarkers {
				for ; next < crashAt; next++ {
					if next >= len(script) {
						break
					}
					d.apply(t, script[next])
				}
				snap, err := store.Latest()
				if err != nil {
					t.Fatalf("latest before crash: %v", err)
				}
				out.Reset()
				d = newDriver(t, mode, store, out)
				if err := d.op.Restore(snap); err != nil {
					t.Fatalf("restore: %v", err)
				}
				for _, cs := range snap.Channels {
					d.sources[cs.Name].SeekOffset(cs.CommittedOffset)
				}
				for i := 0; i < crashAt; i++ {
					s := script[i]
					if s.kind != stepRecord && s.kind != stepWatermark {
						continue
					}
					if ordinals[i] < d.committedOf(s.channel) {
						continue
					}
					d.apply(t, s)
				}
				next = crashAt + 1
			}
			for ; next < len(script); next++ {
				d.apply(t, script[next])
			}

			got := resultTable(d.op.Windows())
			want := resultTable(baseline.op.Windows())
			if !reflect.DeepEqual(got, want) {
				t.Fatalf("multi-crash tables differ\n got=%v\nwant=%v", got, want)
			}
		})
	}
}

// TestAsyncCheckpoint_ConcurrentEmissions drives asynchronous checkpoint
// writes under the race detector while records keep arriving.
func TestAsyncCheckpoint_ConcurrentEmissions(t *testing.T) {
	store := NewMemoryCheckpointStore()
	out := &SliceOutput{}
	op, err := NewOperator(Config{
		Name:            "async",
		Channels:        []string{"a", "b"},
		Mode:            AlignedMode,
		WindowSize:      10,
		AllowedLateness: 2,
		Aggregator:      SumAggregator{},
		Store:           store,
		AsyncCheckpoint: true,
		Clock:           NewManualClock(time.Unix(0, 0)),
		Output:          out,
	})
	if err != nil {
		t.Fatal(err)
	}
	done := make(chan struct{})
	go func() {
		defer close(done)
		for i := int64(0); i < 200; i++ {
			_ = op.PushRecord("a", Record{Key: "k", Timestamp: i, Value: 1})
			if i%5 == 0 {
				_ = op.PushWatermark("a", i)
			}
		}
	}()
	for cp := int64(1); cp <= 4; cp++ {
		_ = op.PushBarrier("a", cp)
		_ = op.PushBarrier("b", cp)
	}
	<-done
	if err := op.WaitPending(); err != nil {
		t.Fatalf("async checkpoint: %v", err)
	}
	ids, err := store.List()
	if err != nil || len(ids) != 4 {
		t.Fatalf("checkpoint ids: %v %v", ids, err)
	}
}

// TestRestore_FileStore verifies gob round-trips through the atomic file
// store preserve window state across a simulated process restart.
func TestRestore_FileStore(t *testing.T) {
	dir := t.TempDir()
	store := NewFileCheckpointStore(dir)
	out := &SliceOutput{}
	op := newRecoveryOperator(t, AlignedMode, store, out)
	must(t, op.PushRecord("a", Record{Key: "k", Timestamp: 1, Value: 7}))
	must(t, op.PushBarrier("a", 1))
	must(t, op.PushBarrier("b", 1))
	must(t, op.PushBarrier("c", 1))

	snap, err := store.Load(1)
	if err != nil {
		t.Fatal(err)
	}
	fresh := newRecoveryOperator(t, AlignedMode, store, &SliceOutput{})
	if err := fresh.Restore(snap); err != nil {
		t.Fatal(err)
	}
	got := resultTable(fresh.Windows())
	if got["k|0"] != 7 {
		t.Fatalf("restored window state mismatch: %v", got)
	}
}
