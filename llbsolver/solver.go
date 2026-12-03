package llbsolver

import (
	"context"
	"errors"
	"sync"
)

type runState int

const (
	stateRunning runState = iota
	stateFinished
	stateCanceled
)

// vertexRun is the single shared execution of one content-addressed vertex.
// Multiple resolvers attach to it as independent, reference-counted waiters.
type vertexRun struct {
	solver       *Solver
	vertex       *Vertex
	masterCancel context.CancelFunc
	done         chan struct{}

	mu      sync.Mutex
	state   runState
	waiters int
	result  *Result
	err     error
}

func (r *vertexRun) waiterCount() int {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.waiters
}

// Solver schedules compiled graphs against a shared two-level cache.
type Solver struct {
	cache *Cache

	mu   sync.Mutex
	runs map[*Vertex]*vertexRun
}

// NewSolver creates a solver. A nil cache is replaced with a fresh one.
func NewSolver(cache *Cache) *Solver {
	if cache == nil {
		cache = NewCache()
	}
	return &Solver{cache: cache, runs: make(map[*Vertex]*vertexRun)}
}

// Cache returns the cache backing the solver.
func (s *Solver) Cache() *Cache { return s.cache }

// WaiterCount reports the number of live waiters on a vertex run. It is
// intended for diagnostics and tests.
func (s *Solver) WaiterCount(v *Vertex) int {
	s.mu.Lock()
	r := s.runs[v]
	s.mu.Unlock()
	if r == nil {
		return 0
	}
	return r.waiterCount()
}

// Solve resolves every root of g concurrently and returns the results in
// root order. Cancelling ctx withdraws every waiter owned by the solve;
// shared vertices keep running while other waiters remain alive.
func (s *Solver) Solve(ctx context.Context, g *Graph) ([]*Result, error) {
	if g == nil {
		return nil, errors.New("llbsolver: nil graph")
	}
	if ctx == nil {
		ctx = context.Background()
	}
	results := make([]*Result, len(g.roots))
	var wg sync.WaitGroup
	var firstErr error
	var errOnce sync.Once
	solveCtx, cancel := context.WithCancel(ctx)
	defer cancel()

	for i, root := range g.roots {
		wg.Add(1)
		go func(index int, vertex *Vertex) {
			defer wg.Done()
			res, err := s.resolve(solveCtx, vertex)
			if err != nil {
				errOnce.Do(func() {
					firstErr = err
					cancel()
				})
				return
			}
			results[index] = res
		}(i, root)
	}
	wg.Wait()
	if firstErr != nil {
		return nil, firstErr
	}
	return results, nil
}

// resolve resolves one vertex on behalf of the caller. It first resolves
// every input concurrently, then attaches a new isolated waiter to the
// vertex's shared run.
func (s *Solver) resolve(ctx context.Context, v *Vertex) (*Result, error) {
	inputCtx, cancelInputs := context.WithCancel(ctx)
	defer cancelInputs()

	inputResults := make([]*Result, len(v.inputs))
	var wg sync.WaitGroup
	var firstErr error
	var errOnce sync.Once
	for i, in := range v.inputs {
		wg.Add(1)
		go func(index int, input *Vertex) {
			defer wg.Done()
			res, err := s.resolve(inputCtx, input)
			if err != nil {
				errOnce.Do(func() {
					firstErr = err
					cancelInputs()
				})
				return
			}
			inputResults[index] = res
		}(i, in)
	}
	wg.Wait()
	if firstErr != nil {
		return nil, firstErr
	}

	run := s.acquire(v, inputResults)
	if !run.wait(ctx) {
		return nil, ctx.Err()
	}
	run.mu.Lock()
	res, err := run.result, run.err
	run.mu.Unlock()
	return res, err
}

// acquire returns the live shared run for v, creating it on first use.
// A finished or canceled run is replaced by a fresh execution.
func (s *Solver) acquire(v *Vertex, inputResults []*Result) *vertexRun {
	s.mu.Lock()
	defer s.mu.Unlock()

	if existing := s.runs[v]; existing != nil {
		existing.mu.Lock()
		running := existing.state == stateRunning
		if running {
			existing.waiters++
		}
		existing.mu.Unlock()
		if running {
			return existing
		}
	}

	// The master context is intentionally detached from any single waiter:
	// the run lives until it finishes or every waiter withdraws.
	runCtx, masterCancel := context.WithCancel(context.Background())
	run := &vertexRun{
		solver:       s,
		vertex:       v,
		masterCancel: masterCancel,
		done:         make(chan struct{}),
		state:        stateRunning,
		waiters:      1,
	}
	s.runs[v] = run
	go s.execute(runCtx, run, inputResults)
	return run
}

// wait blocks on the shared run. On caller cancellation it withdraws exactly
// this waiter and returns immediately with the context error; it never reads
// run state concurrently with the executing goroutine, which alone publishes
// the settled result under the run lock.
func (r *vertexRun) wait(ctx context.Context) bool {
	select {
	case <-r.done:
		return true
	case <-ctx.Done():
		r.withdraw()
		return false
	}
}

// withdraw removes one live waiter. When the last waiter disappears the
// underlying work is cancelled; surviving waiters keep it running.
func (r *vertexRun) withdraw() {
	s := r.solver
	v := r.vertex
	r.mu.Lock()
	if r.state != stateRunning {
		r.mu.Unlock()
		return
	}
	r.waiters--
	if r.waiters == 0 {
		r.masterCancel()
		r.state = stateCanceled
		// Detach the dead run so the next resolver restarts the vertex.
		s.mu.Lock()
		if s.runs[v] == r {
			delete(s.runs, v)
		}
		s.mu.Unlock()
	}
	r.mu.Unlock()
}

// execute runs the two-stage cache resolution and, on a complete miss, the
// vertex exec function. The run settles exactly once via close(done).
func (s *Solver) execute(ctx context.Context, r *vertexRun, inputs []*Result) {
	v := r.vertex
	var (
		res     *Result
		err     error
		slowSum string
		out     *Output
		level   CacheLevel
	)

	// Stage 1: recursive fast digest.
	if rec, ok := s.cache.lookup(v.digest); ok {
		out, level = rec.Output, LevelFast
		res = s.buildResult(v, rec.Output, inputs, CacheKey{
			Vertex: v,
			Level:  level,
			Digest: v.digest,
		})
	} else if v.slow != nil {
		// Stage 2: lazy, asynchronous slow content checksum. A slow hit
		// warms the fast entry so downstream sub-graphs skip in cascade.
		slowSum, err = v.slow(ctx)
		if err == nil {
			if rec, ok := s.cache.lookup(slowSum); ok {
				out, level = rec.Output, LevelSlow
				res = s.buildResult(v, rec.Output, inputs, CacheKey{
					Vertex:       v,
					Level:        LevelSlow,
					Digest:       v.digest,
					SlowChecksum: slowSum,
				})
			}
		}
	}

	// Full miss: run the instruction and record it under the fast key.
	if res == nil && err == nil {
		out, err = v.exec(ctx, inputs)
		level = LevelFast
	}

	// Every successful resolution is recorded under the recursive fast key,
	// including slow-path hits, so downstream solves cascade-skip.
	if err == nil {
		s.cache.store(CacheRecord{
			Digest: v.digest,
			Output: out,
			Level:  level,
		})
		if res == nil {
			res = s.buildResult(v, out, inputs, CacheKey{
				Vertex: v,
				Level:  LevelFast,
				Digest: v.digest,
			})
		}
	}

	canceled := ctx.Err() != nil
	r.mu.Lock()
	if err != nil || canceled {
		r.state = stateCanceled
		if err == nil {
			err = ctx.Err()
		}
		r.err = err
	} else {
		r.state = stateFinished
		r.result = res
	}
	r.mu.Unlock()
	close(r.done)

	// No waiters survived until completion: release run-scoped resources.
	if !canceled {
		r.mu.Lock()
		remaining := r.waiters
		r.mu.Unlock()
		if remaining == 0 {
			r.masterCancel()
		}
	}
}

// buildResult expands the full provenance chain: all input chains first,
// then the vertex's own cache key as the final link.
func (s *Solver) buildResult(v *Vertex, out *Output, inputs []*Result, self CacheKey) *Result {
	size := 1
	for _, in := range inputs {
		size += len(in.Provenance)
	}
	chain := make([]CacheKey, 0, size)
	for _, in := range inputs {
		chain = append(chain, in.Provenance...)
	}
	chain = append(chain, self)
	return &Result{Vertex: v, Output: out, Provenance: chain}
}
