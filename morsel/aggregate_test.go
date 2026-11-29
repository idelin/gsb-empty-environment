package morsel

import (
	"math/rand"
	"path/filepath"
	"testing"
)

func genAggData(n, keySpace int, hotKey int64, hotPct int) [][]int64 {
	rng := rand.New(rand.NewSource(42))
	keys := make([]int64, n)
	vals := make([]int64, n)
	for i := 0; i < n; i++ {
		k := hotKey
		if rng.Intn(100) >= hotPct {
			k = int64(rng.Intn(keySpace))
		}
		keys[i] = k
		vals[i] = int64(i%97) + 1
	}
	return [][]int64{keys, vals}
}

func refAgg(cols [][]int64) map[int64]AggValue {
	ref := make(map[int64]AggValue)
	for i, k := range cols[0] {
		v := ref[k]
		v.Sum += cols[1][i]
		v.Count++
		ref[k] = v
	}
	return ref
}

func collectAgg(out *Collector) map[int64]AggValue {
	got := make(map[int64]AggValue)
	for _, ch := range out.Chunks {
		for i := 0; i < ch.N; i++ {
			k := ch.Cols[0][i]
			v := got[k]
			v.Sum += ch.Cols[1][i]
			v.Count += ch.Cols[2][i]
			got[k] = v
		}
	}
	return got
}

func runAgg(t *testing.T, cols [][]int64, memLimit int64, bs BlockStore, workers, nparts int) (*Collector, *HashAggregate, *BufferManager) {
	t.Helper()
	qc := NewQueryContext()
	bm := NewBufferManager(memLimit)
	out := NewCollector(qc, 0)
	agg := NewHashAggregate(bm, bs, out, nparts)
	ex := NewExecutor(bm, workers)
	ex.AddPipeline(&Pipeline{
		Name:     "agg",
		Src:      NewSliceSource(cols, DefaultMorselSize),
		NewLocal: agg.NewLocal,
		Global:   agg,
	})
	if err := ex.Run(qc); err != nil {
		t.Fatalf("Run: %v", err)
	}
	return out, agg, bm
}

func checkAggResults(t *testing.T, out *Collector, ref map[int64]AggValue) {
	t.Helper()
	got := collectAgg(out)
	if len(got) != len(ref) {
		t.Fatalf("group count = %d, want %d", len(got), len(ref))
	}
	for k, want := range ref {
		if g, ok := got[k]; !ok || g != want {
			t.Fatalf("key %d: got %+v (present=%v), want %+v", k, g, ok, want)
		}
	}
}

func TestHashAggregateParallelSkew(t *testing.T) {
	// 90% of rows hit one hot key: static partitioning would skew badly.
	cols := genAggData(200_000, 5_000, 7, 90)
	ref := refAgg(cols)
	out, agg, bm := runAgg(t, cols, 1<<30, NewMemBlockStore(), 8, 16)
	checkAggResults(t, out, ref)
	if got := bm.Used(); got != 0 {
		t.Fatalf("memory leaked: %d bytes", got)
	}
	if got := agg.Global.SpillCount(); got != 0 {
		t.Fatalf("unexpected spills with huge budget: %d", got)
	}
}

func TestHashAggregateSpillMemStore(t *testing.T) {
	cols := genAggData(100_000, 20_000, -1, 0)
	ref := refAgg(cols)
	bs := NewMemBlockStore()
	const limit = 128 << 10
	out, agg, bm := runAgg(t, cols, limit, bs, 8, 64)
	checkAggResults(t, out, ref)
	if got := agg.Global.SpillCount(); got == 0 {
		t.Fatal("expected spills under tight memory budget, got none")
	}
	if hw := bm.HighWater(); hw > limit {
		t.Fatalf("memory budget violated: high water %d > limit %d", hw, limit)
	}
	if got := bm.Used(); got != 0 {
		t.Fatalf("memory leaked after spill run: %d bytes", got)
	}
	if got := bs.LiveBlocks(); got != 0 {
		t.Fatalf("spill blocks leaked: %d", got)
	}
}

func TestHashAggregateSpillFileStore(t *testing.T) {
	cols := genAggData(60_000, 12_000, -1, 0)
	ref := refAgg(cols)
	dir := t.TempDir()
	bs, err := NewFileBlockStore(filepath.Join(dir, "spill"))
	if err != nil {
		t.Fatalf("NewFileBlockStore: %v", err)
	}
	const limit = 96 << 10
	out, agg, bm := runAgg(t, cols, limit, bs, 4, 64)
	checkAggResults(t, out, ref)
	if got := agg.Global.SpillCount(); got == 0 {
		t.Fatal("expected spills under tight memory budget, got none")
	}
	if hw := bm.HighWater(); hw > limit {
		t.Fatalf("memory budget violated: high water %d > limit %d", hw, limit)
	}
	if got := bm.Used(); got != 0 {
		t.Fatalf("memory leaked after spill run: %d bytes", got)
	}
	if got := bs.LiveBlocks(); got != 0 {
		t.Fatalf("spill files leaked: %d", got)
	}
}
