package morsel

import (
	"errors"
	"sync/atomic"
	"testing"
)

// barrierGlobal is a GlobalSink that counts combines/finalizes and rows,
// used to verify the Sink -> Combine -> Finalize -> Unblock barrier.
type barrierGlobal struct {
	combines  int32
	finalizes int32
	rows      int64
}

type barrierLocal struct {
	g    *barrierGlobal
	rows int64
}

func (l *barrierLocal) Sink(qc *QueryContext, ch *DataChunk) error {
	l.rows += int64(ch.N)
	return nil
}

func (g *barrierGlobal) Combine(qc *QueryContext, l LocalSink) error {
	atomic.AddInt32(&g.combines, 1)
	switch v := l.(type) {
	case *barrierLocal:
		atomic.AddInt64(&g.rows, v.rows)
	case *checkLocal:
		atomic.AddInt64(&g.rows, v.rows)
	}
	return nil
}

func (g *barrierGlobal) Finalize(qc *QueryContext) error {
	atomic.AddInt32(&g.finalizes, 1)
	return nil
}

func (g *barrierGlobal) Abort() {}

// checkLocal fails the test (via violated) if it ever sinks a row before
// the upstream pipeline has been finalized exactly once.
type checkLocal struct {
	barrierLocal
	upstream *barrierGlobal
	violated *int32
}

func (l *checkLocal) Sink(qc *QueryContext, ch *DataChunk) error {
	if got := atomic.LoadInt32(&l.upstream.finalizes); got != 1 {
		atomic.StoreInt32(l.violated, 1)
	}
	return l.barrierLocal.Sink(qc, ch)
}

func constSource(morsels, rowsPer int) *FuncSource {
	return &FuncSource{
		N: morsels,
		F: func(idx int) (DataChunk, error) {
			c := NewDataChunk(1, rowsPer)
			for j := 0; j < rowsPer; j++ {
				c.AppendRow(int64(idx*rowsPer + j))
			}
			return *c, nil
		},
	}
}

func TestBarrierExactlyOnceAndOrdering(t *testing.T) {
	bm := NewBufferManager(1 << 30)
	qc := NewQueryContext()
	ex := NewExecutor(bm, 8)

	up := &barrierGlobal{}
	upPipe := &Pipeline{
		Name:     "upstream",
		Src:      constSource(200, 64),
		NewLocal: func() LocalSink { return &barrierLocal{g: up} },
		Global:   up,
	}
	var violated int32
	down := &barrierGlobal{}
	downPipe := &Pipeline{
		Name: "downstream",
		Src:  constSource(50, 32),
		NewLocal: func() LocalSink {
			return &checkLocal{
				barrierLocal: barrierLocal{g: down},
				upstream:     up,
				violated:     &violated,
			}
		},
		Global:    down,
		DependsOn: []*Pipeline{upPipe},
	}
	ex.AddPipeline(upPipe)
	ex.AddPipeline(downPipe)

	if err := ex.Run(qc); err != nil {
		t.Fatalf("Run: %v", err)
	}
	if got := atomic.LoadInt32(&up.finalizes); got != 1 {
		t.Fatalf("upstream finalized %d times, want exactly 1", got)
	}
	if got := atomic.LoadInt32(&down.finalizes); got != 1 {
		t.Fatalf("downstream finalized %d times, want exactly 1", got)
	}
	if atomic.LoadInt32(&up.combines) == 0 {
		t.Fatal("upstream Combine never ran")
	}
	if got := atomic.LoadInt64(&up.rows); got != 200*64 {
		t.Fatalf("upstream rows = %d, want %d", got, 200*64)
	}
	if got := atomic.LoadInt64(&down.rows); got != 50*32 {
		t.Fatalf("downstream rows = %d, want %d", got, 50*32)
	}
	if atomic.LoadInt32(&violated) != 0 {
		t.Fatal("downstream pipeline received morsels before upstream Finalize completed")
	}
	if got := bm.Used(); got != 0 {
		t.Fatalf("memory not fully released: %d bytes", got)
	}
}

func TestErrorCancelsCleanly(t *testing.T) {
	errBoom := errors.New("boom")
	bs := NewMemBlockStore()
	bm := NewBufferManager(1 << 20)
	qc := NewQueryContext()
	out := NewCollector(qc, 0)
	agg := NewHashAggregate(bm, bs, out, 16)

	src := &FuncSource{
		N: 40,
		F: func(idx int) (DataChunk, error) {
			if idx == 3 {
				return DataChunk{}, errBoom
			}
			c := NewDataChunk(2, 512)
			for j := 0; j < 512; j++ {
				c.AppendRow(int64(j%100), int64(j))
			}
			return *c, nil
		},
	}
	ex := NewExecutor(bm, 8)
	ex.AddPipeline(&Pipeline{
		Name:     "agg",
		Src:      src,
		NewLocal: agg.NewLocal,
		Global:   agg,
	})
	err := ex.Run(qc)
	if !errors.Is(err, errBoom) {
		t.Fatalf("Run error = %v, want %v", err, errBoom)
	}
	if got := bm.Used(); got != 0 {
		t.Fatalf("memory leaked after error cancel: %d bytes", got)
	}
	if got := bs.LiveBlocks(); got != 0 {
		t.Fatalf("spill blocks leaked after error cancel: %d", got)
	}
}
