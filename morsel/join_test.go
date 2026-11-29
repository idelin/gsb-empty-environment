package morsel

import (
	"runtime"
	"testing"
	"time"
)

// genJoinData builds build/probe inputs. Build has dupBuild payloads per
// key in [0, buildKeys); probe keys range over [0, probeKeys) so some
// probe rows have no match.
func genJoinData(buildN int, buildKeys int64, probeN int, probeKeys int64) (build, probe [][]int64) {
	bk := make([]int64, buildN)
	bp := make([]int64, buildN)
	for i := 0; i < buildN; i++ {
		bk[i] = int64(i) % buildKeys
		bp[i] = int64(i)*3 + 1
	}
	pk := make([]int64, probeN)
	pp := make([]int64, probeN)
	for i := 0; i < probeN; i++ {
		pk[i] = (int64(i) * 7) % probeKeys
		pp[i] = int64(i)*5 + 2
	}
	return [][]int64{bk, bp}, [][]int64{pk, pp}
}

func runJoin(t *testing.T, build, probe [][]int64, memLimit int64, bs BlockStore, workers, nparts int, limit int64) (*Collector, *HashJoinBuild, *BufferManager, *QueryContext) {
	t.Helper()
	qc := NewQueryContext()
	bm := NewBufferManager(memLimit)
	out := NewCollector(qc, limit)
	b := NewHashJoinBuild(bm, bs, nparts)
	p := NewHashJoinProbe(b, out)

	buildPipe := &Pipeline{
		Name:     "join-build",
		Src:      NewSliceSource(build, DefaultMorselSize),
		NewLocal: b.NewLocal,
		Global:   b,
	}
	probePipe := &Pipeline{
		Name:      "join-probe",
		Src:       NewSliceSource(probe, DefaultMorselSize),
		NewLocal:  p.NewLocal,
		Global:    NopGlobal{},
		DependsOn: []*Pipeline{buildPipe},
	}
	ex := NewExecutor(bm, workers)
	ex.AddPipeline(buildPipe)
	ex.AddPipeline(probePipe)
	if err := ex.Run(qc); err != nil {
		t.Fatalf("Run: %v", err)
	}
	return out, b, bm, qc
}

func TestHashJoinSpillTwoPhase(t *testing.T) {
	const buildKeys, probeKeys = 10_000, 12_000
	build, probe := genJoinData(40_000, buildKeys, 80_000, probeKeys)

	// Reference: expected output row count per key.
	buildCnt := make(map[int64]int64)
	for _, k := range build[0] {
		buildCnt[k]++
	}
	probeCnt := make(map[int64]int64)
	for _, k := range probe[0] {
		probeCnt[k]++
	}
	wantPerKey := make(map[int64]int64)
	var wantTotal int64
	for k, pc := range probeCnt {
		if bc, ok := buildCnt[k]; ok {
			wantPerKey[k] = bc * pc
			wantTotal += bc * pc
		}
	}

	bs := NewMemBlockStore()
	const limit = 192 << 10
	out, b, bm, _ := runJoin(t, build, probe, limit, bs, 8, 64, 0)

	if got := b.Table.SpillCount(); got == 0 {
		t.Fatal("expected build-side spills under tight memory budget, got none")
	}
	if hw := bm.HighWater(); hw > limit {
		t.Fatalf("memory budget violated: high water %d > limit %d", hw, limit)
	}
	if out.Rows != wantTotal {
		t.Fatalf("join output rows = %d, want %d", out.Rows, wantTotal)
	}
	gotPerKey := make(map[int64]int64)
	for _, ch := range out.Chunks {
		for i := 0; i < ch.N; i++ {
			gotPerKey[ch.Cols[0][i]]++
		}
	}
	for k, want := range wantPerKey {
		if got := gotPerKey[k]; got != want {
			t.Fatalf("key %d: got %d output rows, want %d", k, got, want)
		}
	}
	if got := bm.Used(); got != 0 {
		t.Fatalf("memory leaked after join: %d bytes", got)
	}
	if got := bs.LiveBlocks(); got != 0 {
		t.Fatalf("spill blocks leaked after join: %d", got)
	}
}

func TestHashJoinLimitCancelNoLeak(t *testing.T) {
	before := runtime.NumGoroutine()

	build, probe := genJoinData(20_000, 5_000, 200_000, 5_000)
	bs := NewMemBlockStore()
	const rowLimit = 5_000
	out, _, bm, qc := runJoin(t, build, probe, 256<<10, bs, 8, 32, rowLimit)

	if !qc.LimitHit() {
		t.Fatal("expected LIMIT to stop the query")
	}
	if out.Rows != rowLimit {
		t.Fatalf("LIMIT output rows = %d, want exactly %d", out.Rows, rowLimit)
	}
	if got := bm.Used(); got != 0 {
		t.Fatalf("memory leaked after LIMIT cancel: %d bytes", got)
	}
	if got := bs.LiveBlocks(); got != 0 {
		t.Fatalf("spill blocks leaked after LIMIT cancel: %d", got)
	}

	// Workers are joined inside Run; nothing may leak.
	time.Sleep(50 * time.Millisecond)
	if after := runtime.NumGoroutine(); after > before {
		t.Fatalf("goroutine leak: before=%d after=%d", before, after)
	}
}
