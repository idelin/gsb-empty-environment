package morsel

import (
	"fmt"
	"sync"
	"sync/atomic"
	"time"
)

// LocalSink is the per-worker sink state of a pipeline. Each worker owns
// at most one instance per pipeline, so Sink needs no internal locking
// beyond what shared resources (BufferManager, collectors) require.
type LocalSink interface {
	Sink(qc *QueryContext, ch *DataChunk) error
}

// GlobalSink is the shared sink state of a pipeline. The executor
// guarantees the barrier: Combine is called for every non-nil local
// state, then Finalize exactly once, and only afterwards dependent
// pipelines are unblocked. Abort is always called exactly once when the
// query ends (success, LIMIT or error) and must release every remaining
// resource.
type GlobalSink interface {
	Combine(qc *QueryContext, l LocalSink) error
	Finalize(qc *QueryContext) error
	Abort()
}

// Pipeline is one linear chain in the query DAG, terminated by a
// pipeline breaker (its GlobalSink).
type Pipeline struct {
	Name      string
	Src       Source
	NewLocal  func() LocalSink
	Global    GlobalSink
	DependsOn []*Pipeline
}

// NopGlobal is a GlobalSink for pipelines whose local sinks produce the
// final output themselves (e.g. the HashJoin probe side).
type NopGlobal struct{}

func (NopGlobal) Combine(*QueryContext, LocalSink) error { return nil }
func (NopGlobal) Finalize(*QueryContext) error           { return nil }
func (NopGlobal) Abort()                                 {}

// pipeRun is the runtime state of one pipeline.
type pipeRun struct {
	pl          *Pipeline
	total       int
	next        int64
	active      int32
	ready       int32
	sealed      int32
	pendingDeps int32
	locals      []LocalSink
	mu          sync.Mutex
	dependents  []*pipeRun
}

func (pr *pipeRun) localSink(wid int) LocalSink {
	pr.mu.Lock()
	defer pr.mu.Unlock()
	l := pr.locals[wid]
	if l == nil {
		l = pr.pl.NewLocal()
		pr.locals[wid] = l
	}
	return l
}

type runState struct {
	prs      []*pipeRun
	terminal int32
}

// Executor runs a pipeline DAG over a fixed worker pool. Morsels are
// dispatched through a lock-free atomic counter shared by all workers,
// so idle workers steal work from any ready pipeline and no static
// partitioning skew can occur.
type Executor struct {
	BM        *BufferManager
	Workers   int
	pipelines []*Pipeline
	notify    chan struct{}
}

// NewExecutor creates an executor with the given buffer manager and
// worker count.
func NewExecutor(bm *BufferManager, workers int) *Executor {
	if workers < 1 {
		workers = 1
	}
	return &Executor{BM: bm, Workers: workers, notify: make(chan struct{}, 1)}
}

// AddPipeline appends a pipeline to the DAG. Must be called before Run.
func (e *Executor) AddPipeline(p *Pipeline) { e.pipelines = append(e.pipelines, p) }

func (e *Executor) signal() {
	select {
	case e.notify <- struct{}{}:
	default:
	}
}

// Run executes the DAG and returns the first error, if any. It always
// waits for every worker to exit and then aborts all sinks, so on return
// all memory is released and all temporary blocks are deleted.
func (e *Executor) Run(qc *QueryContext) error {
	n := len(e.pipelines)
	if n == 0 {
		return nil
	}
	idx := make(map[*Pipeline]int, n)
	prs := make([]*pipeRun, n)
	for i, p := range e.pipelines {
		idx[p] = i
		prs[i] = &pipeRun{
			pl:     p,
			total:  p.Src.NumMorsels(),
			locals: make([]LocalSink, e.Workers),
		}
	}
	for i, p := range e.pipelines {
		for _, d := range p.DependsOn {
			j, ok := idx[d]
			if !ok {
				return fmt.Errorf("morsel: pipeline %q depends on a pipeline not in this executor", p.Name)
			}
			prs[i].pendingDeps++
			prs[j].dependents = append(prs[j].dependents, prs[i])
		}
	}
	for _, pr := range prs {
		if atomic.LoadInt32(&pr.pendingDeps) == 0 {
			atomic.StoreInt32(&pr.ready, 1)
		}
	}
	rs := &runState{prs: prs}
	var wg sync.WaitGroup
	for w := 0; w < e.Workers; w++ {
		wg.Add(1)
		go e.worker(qc, rs, w, &wg)
	}
	wg.Wait()
	// Cleanup: release every remaining resource, even on error / LIMIT.
	for _, pr := range prs {
		pr.mu.Lock()
		for _, l := range pr.locals {
			if l == nil {
				continue
			}
			if a, ok := l.(interface{ Abort() }); ok {
				a.Abort()
			}
		}
		pr.mu.Unlock()
		pr.pl.Global.Abort()
	}
	return qc.Err()
}

func (e *Executor) worker(qc *QueryContext, rs *runState, wid int, wg *sync.WaitGroup) {
	defer wg.Done()
	for {
		if qc.Canceled() {
			return
		}
		if int(atomic.LoadInt32(&rs.terminal)) >= len(rs.prs) {
			return
		}
		progressed := false
		for _, pr := range rs.prs {
			if atomic.LoadInt32(&pr.ready) == 0 || atomic.LoadInt32(&pr.sealed) != 0 {
				continue
			}
			if e.workOn(qc, rs, pr, wid) {
				progressed = true
			}
		}
		if !progressed {
			select {
			case <-e.notify:
			case <-qc.Done():
			case <-time.After(2 * time.Millisecond):
			}
		}
	}
}

// workOn drains morsels of pr until the morsel counter is exhausted, the
// query is canceled, or an error occurs. The last worker to leave an
// exhausted pipeline seals it (Combine + Finalize + unblock), exactly
// once.
func (e *Executor) workOn(qc *QueryContext, rs *runState, pr *pipeRun, wid int) bool {
	atomic.AddInt32(&pr.active, 1)
	worked := false
	for !qc.Canceled() {
		i := atomic.AddInt64(&pr.next, 1) - 1
		if i >= int64(pr.total) {
			break
		}
		worked = true
		l := pr.localSink(wid)
		ch, err := pr.pl.Src.Morsel(int(i))
		if err != nil {
			qc.Fail(err)
			break
		}
		if err := l.Sink(qc, &ch); err != nil {
			qc.Fail(err)
			break
		}
	}
	last := atomic.AddInt32(&pr.active, -1) == 0
	if last && atomic.CompareAndSwapInt32(&pr.sealed, 0, 1) {
		e.seal(qc, rs, pr)
	}
	return worked
}

// seal performs the Combine -> Finalize -> Unblock-Downstream barrier
// for one pipeline. It runs at most once per pipeline (guarded by the
// sealed CAS in workOn) and only after every worker left the pipeline.
func (e *Executor) seal(qc *QueryContext, rs *runState, pr *pipeRun) {
	if !qc.Canceled() {
		pr.mu.Lock()
		locals := append([]LocalSink(nil), pr.locals...)
		pr.mu.Unlock()
		for _, l := range locals {
			if l == nil {
				continue
			}
			if err := pr.pl.Global.Combine(qc, l); err != nil {
				qc.Fail(err)
				break
			}
		}
		if !qc.Canceled() {
			if err := pr.pl.Global.Finalize(qc); err != nil {
				qc.Fail(err)
			}
		}
	}
	atomic.AddInt32(&rs.terminal, 1)
	for _, dep := range pr.dependents {
		if atomic.AddInt32(&dep.pendingDeps, -1) == 0 {
			atomic.StoreInt32(&dep.ready, 1)
		}
	}
	e.signal()
}
