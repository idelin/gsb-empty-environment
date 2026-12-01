package stream

import (
	"reflect"
	"testing"
	"time"
)

// step is one deterministic action in a replay script.
type step struct {
	kind       int // 0 record, 1 watermark, 2 barrier fan-in, 3 idle tick
	channel    string
	record     Record
	watermark  int64
	barrierID  int64
	advance    time.Duration
	checkpoint bool // snapshot the output length right after this step
	crash      bool // crash right after this step
}

const (
	stepRecord = iota
	stepWatermark
	stepBarrier
	stepTick
	stepCrash
)

// replayScript is a multi-channel workload exercising windows,
// corrections, side output, idleness and several checkpoints.
func replayScript() []step {
	return []step{
		{kind: stepRecord, channel: "a", record: Record{Key: "k1", Timestamp: 10, Value: 1}},
		{kind: stepRecord, channel: "b", record: Record{Key: "k1", Timestamp: 20, Value: 2}},
		{kind: stepRecord, channel: "c", record: Record{Key: "k2", Timestamp: 30, Value: 3}},
		{kind: stepWatermark, channel: "a", watermark: 40},
		{kind: stepBarrier, barrierID: 1, checkpoint: true},

		{kind: stepRecord, channel: "a", record: Record{Key: "k1", Timestamp: 15, Value: 10}},
		{kind: stepRecord, channel: "b", record: Record{Key: "k2", Timestamp: 25, Value: 20}},
		{kind: stepWatermark, channel: "a", watermark: 90},
		{kind: stepWatermark, channel: "b", watermark: 95},
		{kind: stepBarrier, barrierID: 2, checkpoint: true},

		// Fire window [0,100) once all three channels pass 100.
		{kind: stepWatermark, channel: "c", watermark: 100},
		{kind: stepWatermark, channel: "a", watermark: 100},
		{kind: stepWatermark, channel: "b", watermark: 100},
		{kind: stepRecord, channel: "c", record: Record{Key: "k1", Timestamp: 30, Value: 7}},
		{kind: stepBarrier, barrierID: 3, checkpoint: true},

		// Late correction within allowedLateness (window end 100 + 50).
		{kind: stepRecord, channel: "a", record: Record{Key: "k1", Timestamp: 40, Value: 5}},
		{kind: stepWatermark, channel: "a", watermark: 130},
		{kind: stepWatermark, channel: "b", watermark: 130},
		{kind: stepBarrier, barrierID: 4, checkpoint: true},
		{kind: stepCrash, crash: true},

		// After the crash: purge windows at WM 150, then a droppable
		// late record goes to the side output.
		{kind: stepWatermark, channel: "c", watermark: 150},
		{kind: stepWatermark, channel: "a", watermark: 150},
		{kind: stepWatermark, channel: "b", watermark: 150},
		{kind: stepRecord, channel: "b", record: Record{Key: "k2", Timestamp: 10, Value: 99}},

		// A fresh window starts after the purge.
		{kind: stepRecord, channel: "c", record: Record{Key: "k1", Timestamp: 160, Value: 8}},
		{kind: stepRecord, channel: "a", record: Record{Key: "k1", Timestamp: 170, Value: 4}},
		{kind: stepTick, advance: 20 * time.Second},
		{kind: stepBarrier, barrierID: 5, checkpoint: true},
		{kind: stepWatermark, channel: "a", watermark: 200},
		{kind: stepWatermark, channel: "b", watermark: 200},
		{kind: stepWatermark, channel: "c", watermark: 200},
	}
}

type runResult struct {
	log       []LogEntry
	committed map[string]int64
	op        *Operator
}

type driver struct {
	op      *Operator
	sources map[string]*Source
}

func newDriver(t *testing.T, mode CheckpointMode, store CheckpointStore, out *SliceOutput) *driver {
	op := newRecoveryOperator(t, mode, store, out)
	sources := map[string]*Source{}
	for _, name := range op.order {
		sources[name] = NewSource(name)
	}
	return &driver{op: op, sources: sources}
}

// channelOrdinal maps each offset-bearing script step to its per-channel
// source ordinal (records and watermarks only).
func channelOrdinals(script []step) map[int]int64 {
	counters := make(map[string]int64)
	out := make(map[int]int64)
	for i, s := range script {
		if s.kind != stepRecord && s.kind != stepWatermark {
			continue
		}
		out[i] = counters[s.channel]
		counters[s.channel]++
	}
	return out
}

func (d *driver) apply(t *testing.T, s step) {
	t.Helper()
	switch s.kind {
	case stepRecord:
		if err := d.sources[s.channel].EmitRecord(d.op, s.record); err != nil {
			t.Fatalf("record step: %v", err)
		}
	case stepWatermark:
		if err := d.sources[s.channel].EmitWatermark(d.op, s.watermark); err != nil {
			t.Fatalf("watermark step: %v", err)
		}
	case stepBarrier:
		for _, ch := range d.op.order {
			if err := d.sources[ch].EmitBarrier(d.op, s.barrierID); err != nil {
				t.Fatalf("barrier step on %s: %v", ch, err)
			}
		}
		if err := d.op.WaitPending(); err != nil {
			t.Fatalf("checkpoint write: %v", err)
		}
	case stepTick:
		d.op.cfg.Clock.(*ManualClock).Advance(s.advance)
		d.op.CheckIdle()
	case stepCrash:
		// No runtime action: the driver simulates process failure.
	}
}

func newRecoveryOperator(t *testing.T, mode CheckpointMode, store CheckpointStore, out *SliceOutput) *Operator {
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
		Output:          out,
	})
	if err != nil {
		t.Fatalf("NewOperator: %v", err)
	}
	return op
}

// runFaultFree executes the whole script without failures.
func runFaultFree(t *testing.T, mode CheckpointMode) runResult {
	store := NewMemoryCheckpointStore()
	out := &SliceOutput{}
	d := newDriver(t, mode, store, out)
	script := replayScript()
	for _, s := range script {
		d.apply(t, s)
	}
	return runResult{log: out.Entries(), committed: committedOffsets(d.op), op: d.op}
}

func committedOffsets(op *Operator) map[string]int64 {
	op.mu.Lock()
	defer op.mu.Unlock()
	out := make(map[string]int64, len(op.order))
	for _, name := range op.order {
		out[name] = op.channels[name].committedOffset
	}
	return out
}

// runWithCrash executes the script until a crash marker, restores from
// restoreCheckpoint and replays every step from the crash point onward.
func runWithCrash(t *testing.T, mode CheckpointMode, restoreCheckpoint int64) runResult {
	store := NewMemoryCheckpointStore()
	out := &SliceOutput{}
	d := newDriver(t, mode, store, out)
	script := replayScript()

	crashAt := -1
	for i, s := range script {
		if s.crash {
			crashAt = i
			break
		}
	}
	if crashAt < 0 {
		t.Fatal("script has no crash marker")
	}

	// Phase 1: run up to and including the crash marker, then "crash".
	for i := 0; i <= crashAt; i++ {
		d.apply(t, script[i])
	}

	// Phase 2: restore from the requested checkpoint into a fresh operator.
	snap, err := store.Load(restoreCheckpoint)
	if err != nil {
		t.Fatalf("load checkpoint %d: %v", restoreCheckpoint, err)
	}
	out.Reset()
	d = newDriver(t, mode, store, out)
	if err := d.op.Restore(snap); err != nil {
		t.Fatalf("restore: %v", err)
	}
	for _, cs := range snap.Channels {
		d.sources[cs.Name].SeekOffset(cs.CommittedOffset)
	}
	ordinals := channelOrdinals(script)

	// Phase 2b: replay every pre-crash record/watermark step whose source
	// ordinal is beyond the restored committed offset. Aligned checkpoints
	// rely on this source replay for buffered elements; unaligned
	// checkpoints have committed everything, so the set is empty.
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

	// Phase 3: replay every step strictly after the crash. Checkpoint
	// steps before the crash point are not re-executed.
	for i := crashAt + 1; i < len(script); i++ {
		s := script[i]
		if s.kind == stepBarrier {
			if d.op.align != nil && d.op.align.barrierID == s.barrierID {
				continue
			}
		}
		d.apply(t, s)
	}
	return runResult{log: out.Entries(), committed: committedOffsets(d.op), op: d.op}
}

func (d *driver) committedOf(channel string) int64 {
	d.op.mu.Lock()
	defer d.op.mu.Unlock()
	return d.op.channels[channel].committedOffset
}

// resultTable folds materialized window results into a comparable table.
func resultTable(results []WindowResult) map[string]float64 {
	table := make(map[string]float64, len(results))
	for _, r := range results {
		key := r.Key + "|" + itoa(r.Window.Start)
		table[key] = r.Value
	}
	return table
}

func lateMultiset(entries []LogEntry) []Record {
	var out []Record
	for _, e := range entries {
		if e.Kind == LogLate {
			out = append(out, e.Late)
		}
	}
	return out
}

func TestRecovery_MatchesFaultFree_AllCheckpoints(t *testing.T) {
	for _, mode := range []CheckpointMode{AlignedMode, UnalignedMode} {
		t.Run(mode.String(), func(t *testing.T) {
			baseline := runFaultFree(t, mode)
			baselineTable := resultTable(baseline.op.Windows())
			for _, checkpoint := range []int64{1, 2, 3, 4} {
				t.Run("checkpoint-"+itoa(checkpoint), func(t *testing.T) {
					recovered := runWithCrash(t, mode, checkpoint)

					gotTable := resultTable(recovered.op.Windows())
					wantTable := baselineTable
					if !reflect.DeepEqual(gotTable, wantTable) {
						t.Fatalf("mode=%s cp=%d window tables differ\n got=%v\nwant=%v",
							mode, checkpoint, gotTable, wantTable)
					}
					gotLate := lateMultiset(recovered.log)
					wantLate := lateMultiset(baseline.log)
					if !reflect.DeepEqual(gotLate, wantLate) {
						t.Fatalf("mode=%s cp=%d late outputs differ\n got=%v\nwant=%v",
							mode, checkpoint, gotLate, wantLate)
					}
					if !reflect.DeepEqual(recovered.committed, baseline.committed) {
						t.Fatalf("mode=%s cp=%d committed offsets differ\n got=%v\nwant=%v",
							mode, checkpoint, recovered.committed, baseline.committed)
					}
				})
			}
		})
	}
}

func TestRecovery_LatestCheckpoint_StrictSuffixEquality(t *testing.T) {
	for _, mode := range []CheckpointMode{AlignedMode, UnalignedMode} {
		t.Run(mode.String(), func(t *testing.T) {
			script := replayScript()

			crashAt := -1
			for i, s := range script {
				if s.crash {
					crashAt = i
					break
				}
			}

			// Fault-free reference run: capture the full log and the
			// length of the prefix that was durable at crash time.
			baseStore := NewMemoryCheckpointStore()
			baseOut := &SliceOutput{}
			base := newDriver(t, mode, baseStore, baseOut)
			for i, s := range script {
				base.apply(t, s)
				if i == crashAt-1 {
					break
				}
			}
			prefixLen := baseOut.Len()
			fullLog := runFaultFree(t, mode).log

			// Crashed run: execute the same durable prefix, then restore
			// from the latest checkpoint and continue the suffix.
			store := NewMemoryCheckpointStore()
			out := &SliceOutput{}
			d := newDriver(t, mode, store, out)
			for i := 0; i < crashAt; i++ {
				d.apply(t, script[i])
			}

			snap, err := store.Latest()
			if err != nil {
				t.Fatalf("latest: %v", err)
			}
			out.Reset()
			d = newDriver(t, mode, store, out)
			if err := d.op.Restore(snap); err != nil {
				t.Fatalf("restore latest: %v", err)
			}
			for _, cs := range snap.Channels {
				d.sources[cs.Name].SeekOffset(cs.CommittedOffset)
			}
			for i := crashAt + 1; i < len(script); i++ {
				d.apply(t, script[i])
			}

			got := out.Entries()
			want := fullLog[prefixLen:]
			for i := range got {
				got[i].Seq = 0
			}
			for i := range want {
				want[i].Seq = 0
			}
			if !reflect.DeepEqual(got, want) {
				t.Fatalf("mode=%s strict suffix mismatch\n got=%+v\nwant=%+v",
					mode, got, want)
			}
		})
	}
}
