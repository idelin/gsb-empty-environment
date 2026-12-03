package llbsolver

import (
	"context"
	"errors"
	"fmt"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

// ---- test helpers ---------------------------------------------------------

func noopExec(context.Context, []*Result) (*Output, error) {
	return &Output{}, nil
}

func countingExec(counter *int32) ExecFunc {
	return func(context.Context, []*Result) (*Output, error) {
		atomic.AddInt32(counter, 1)
		return &Output{}, nil
	}
}

// gate serializes a blocking exec across successive runs of one vertex.
type gate struct {
	mu      sync.Mutex
	started chan struct{}
	release chan struct{}
}

func newGate() *gate {
	g := &gate{}
	g.reset()
	return g
}

func (g *gate) reset() {
	g.started = make(chan struct{})
	g.release = make(chan struct{})
}

func (g *gate) blockingExec() ExecFunc {
	return func(ctx context.Context, _ []*Result) (*Output, error) {
		g.mu.Lock()
		started := g.started
		release := g.release
		g.mu.Unlock()
		close(started)
		select {
		case <-release:
			return &Output{}, nil
		case <-ctx.Done():
			return nil, ctx.Err()
		}
	}
}

func waitFor(t *testing.T, cond func() bool, msg string) {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		if cond() {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("timed out waiting for %s", msg)
}

func waitChan(t *testing.T, ch <-chan struct{}, msg string) {
	t.Helper()
	select {
	case <-ch:
	case <-time.After(5 * time.Second):
		t.Fatalf("timed out waiting for %s", msg)
	}
}

func containsString(list []string, want string) bool {
	for _, item := range list {
		if item == want {
			return true
		}
	}
	return false
}

// ---- compilation ----------------------------------------------------------

func TestCompileRejectsCycle(t *testing.T) {
	a := &Op{ID: "a", Meta: "m-a", Exec: noopExec}
	b := &Op{ID: "b", Meta: "m-b", Exec: noopExec}
	c := &Op{ID: "c", Meta: "m-c", Exec: noopExec}
	a.Inputs = []*Output{b.Out()}
	b.Inputs = []*Output{c.Out()}
	c.Inputs = []*Output{a.Out()}

	_, err := Compile([]*Output{a.Out()})
	if err == nil {
		t.Fatal("expected cycle error, got nil")
	}
	var ce *CycleError
	if !errors.As(err, &ce) {
		t.Fatalf("expected *CycleError, got %T: %v", err, err)
	}
	got := fmt.Sprint(ce.Path)
	for _, want := range []string{"a", "b", "c", "a"} {
		if !containsString(ce.Path, want) {
			t.Fatalf("cycle path %s missing %q", got, want)
		}
	}
	if ce.Path[0] != ce.Path[len(ce.Path)-1] {
		t.Fatalf("cycle path must close on the repeated vertex: %v", ce.Path)
	}
}

func TestCompileDeduplicatesAndTopologicallyOrders(t *testing.T) {
	var runs int32
	exec := countingExec(&runs)

	// Two structurally identical source ops with different labels merge.
	src1 := &Op{ID: "src-1", Meta: "source", Exec: exec}
	src2 := &Op{ID: "src-2", Meta: "source", Exec: exec}
	left := &Op{ID: "left", Meta: "branch", Inputs: []*Output{src1.Out()}, Exec: exec}
	right := &Op{ID: "right", Meta: "branch", Inputs: []*Output{src2.Out()}, Exec: exec}
	merge := &Op{ID: "merge", Meta: "merge", Inputs: []*Output{left.Out(), right.Out()}, Exec: exec}

	g, err := Compile([]*Output{merge.Out()})
	if err != nil {
		t.Fatalf("compile: %v", err)
	}

	// src1/src2 and left/right are content-identical pairs: 3 vertices.
	if len(g.Order()) != 3 {
		t.Fatalf("expected 3 unique vertices, got %d", len(g.Order()))
	}
	if src1.digest() != src2.digest() || left.digest() != right.digest() {
		t.Fatal("content-identical ops must hash equally")
	}

	// Dependency-first ordering: every vertex follows all its inputs.
	pos := map[string]int{}
	for i, v := range g.Order() {
		pos[v.Digest()] = i
	}
	for _, v := range g.Order() {
		for _, in := range v.Inputs() {
			if pos[in.Digest()] >= pos[v.Digest()] {
				t.Fatalf("vertex %s precedes its input %s", v.ID(), in.ID())
			}
		}
	}

	res, err := NewSolver(nil).Solve(context.Background(), g)
	if err != nil {
		t.Fatalf("solve: %v", err)
	}
	if len(res) != 1 {
		t.Fatalf("expected one root result, got %d", len(res))
	}
	if got := atomic.LoadInt32(&runs); got != 3 {
		t.Fatalf("each shared vertex must run once; exec count = %d, want 3", got)
	}
}

// ---- two-level cache ------------------------------------------------------

func TestTwoLevelCacheSlowHitCascadesDownstream(t *testing.T) {
	var slowCalls int32
	var execCalls int32

	src := &Op{
		ID:   "src",
		Meta: "source",
		Exec: countingExec(&execCalls),
		Slow: func(context.Context) (string, error) {
			atomic.AddInt32(&slowCalls, 1)
			return "checksum-src", nil
		},
	}
	down := &Op{
		ID:     "down",
		Meta:   "compile",
		Inputs: []*Output{src.Out()},
		Exec:   countingExec(&execCalls),
	}

	g, err := Compile([]*Output{down.Out()})
	if err != nil {
		t.Fatalf("compile: %v", err)
	}

	// Pre-populate the slow checksum key as if a previous build produced it.
	solver := NewSolver(nil)
	solver.Cache().Store(CacheRecord{
		Digest: "checksum-src",
		Output: &Output{Payload: "restored-source"},
		Level:  LevelSlow,
	})

	res, err := solver.Solve(context.Background(), g)
	if err != nil {
		t.Fatalf("solve: %v", err)
	}
	root := res[0]
	if atomic.LoadInt32(&slowCalls) != 1 {
		t.Fatalf("slow checksum must be evaluated once, got %d", slowCalls)
	}
	// The source is restored from the slow entry; only downstream executes.
	if atomic.LoadInt32(&execCalls) != 1 {
		t.Fatalf("expected exactly one exec (downstream), got %d", execCalls)
	}

	var srcKey, downKey *CacheKey
	for i := range root.Provenance {
		key := &root.Provenance[i]
		switch key.Vertex.ID() {
		case "src":
			srcKey = key
		case "down":
			downKey = key
		}
	}
	if srcKey == nil || downKey == nil {
		t.Fatalf("provenance missing links: %+v", root.Provenance)
	}
	if srcKey.Level != LevelSlow || srcKey.SlowChecksum != "checksum-src" {
		t.Fatalf("source must be a slow hit, got %+v", srcKey)
	}
	if downKey.Level != LevelFast {
		t.Fatalf("downstream must be a fast entry, got %+v", downKey)
	}

	// The slow hit warmed the fast key: a second solve skips both vertices.
	atomic.StoreInt32(&execCalls, 0)
	atomic.StoreInt32(&slowCalls, 0)
	if _, err := solver.Solve(context.Background(), g); err != nil {
		t.Fatalf("second solve: %v", err)
	}
	if atomic.LoadInt32(&execCalls) != 0 || atomic.LoadInt32(&slowCalls) != 0 {
		t.Fatalf("warmed cache must cascade-skip the whole sub-graph")
	}
}

func TestSlowChecksumIsLazyAndAsync(t *testing.T) {
	entered := make(chan struct{})
	release := make(chan struct{})
	src := &Op{
		ID:   "src",
		Meta: "source",
		Exec: noopExec,
		Slow: func(ctx context.Context) (string, error) {
			close(entered)
			select {
			case <-release:
				return "missing-checksum", nil
			case <-ctx.Done():
				return "", ctx.Err()
			}
		},
	}
	g, err := Compile([]*Output{src.Out()})
	if err != nil {
		t.Fatalf("compile: %v", err)
	}

	solver := NewSolver(nil)
	done := make(chan struct{})
	var res []*Result
	var solveErr error
	go func() {
		res, solveErr = solver.Solve(context.Background(), g)
		close(done)
	}()

	// The slow checksum runs in its own goroutine while the solve is pending.
	waitChan(t, entered, "slow checksum goroutine")
	select {
	case <-done:
		t.Fatal("solve must stay blocked while the slow checksum is in flight")
	default:
	}
	close(release)
	waitChan(t, done, "solve completion")
	if solveErr != nil {
		t.Fatalf("solve: %v", solveErr)
	}
	if res[0].Provenance[0].Level != LevelFast {
		t.Fatal("a slow miss followed by exec is recorded as a fast entry")
	}
}

// ---- cancellation ---------------------------------------------------------

func TestDiamondPartialCancellationKeepsSharedVertexAlive(t *testing.T) {
	g1 := newGate()
	var branchRuns int32
	var sharedRuns int32

	shared := &Op{
		ID:   "shared",
		Meta: "shared",
		Exec: func(ctx context.Context, in []*Result) (*Output, error) {
			atomic.AddInt32(&sharedRuns, 1)
			return g1.blockingExec()(ctx, in)
		},
	}
	left := &Op{ID: "left", Meta: "left", Inputs: []*Output{shared.Out()}, Exec: countingExec(&branchRuns)}
	right := &Op{ID: "right", Meta: "right", Inputs: []*Output{shared.Out()}, Exec: countingExec(&branchRuns)}

	g, err := Compile([]*Output{left.Out(), right.Out()})
	if err != nil {
		t.Fatalf("compile: %v", err)
	}
	solver := NewSolver(nil)

	ctx1, cancel1 := context.WithCancel(context.Background())
	ctx2, cancel2 := context.WithCancel(context.Background())
	t.Cleanup(func() {
		cancel1()
		cancel2()
	})

	err1 := make(chan error, 1)
	err2 := make(chan error, 1)
	leftVertex, ok := g.VertexByDigest(left.digest())
	if !ok {
		t.Fatal("left vertex missing from compiled graph")
	}
	rightVertex, ok := g.VertexByDigest(right.digest())
	if !ok {
		t.Fatal("right vertex missing from compiled graph")
	}
	var sharedVertex *Vertex
	for _, v := range g.Order() {
		if v.ID() == "shared" {
			sharedVertex = v
		}
	}
	// Each diamond branch attaches exactly one isolated waiter to the
	// shared ancestor, so the reference count is deterministic.
	go func() { _, err := solver.resolve(ctx1, leftVertex); err1 <- err }()
	go func() { _, err := solver.resolve(ctx2, rightVertex); err2 <- err }()

	waitFor(t, func() bool { return solver.WaiterCount(sharedVertex) == 2 }, "two waiters on shared vertex")
	waitChan(t, g1.started, "shared vertex execution")

	// One branch abandons the wait; the shared vertex must survive.
	cancel1()
	select {
	case err := <-err1:
		if !errors.Is(err, context.Canceled) {
			t.Fatalf("canceled branch error = %v, want context.Canceled", err)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("canceled branch did not return")
	}
	waitFor(t, func() bool { return solver.WaiterCount(sharedVertex) == 1 }, "single surviving waiter")

	// The still-running vertex must not have been torn down.
	select {
	case <-g1.release:
		t.Fatal("shared work was cancelled despite a surviving waiter")
	default:
	}

	close(g1.release)
	select {
	case err := <-err2:
		if err != nil {
			t.Fatalf("surviving branch failed: %v", err)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("surviving branch did not complete")
	}
	if got := atomic.LoadInt32(&branchRuns); got != 1 {
		t.Fatalf("only the surviving branch must execute, got %d runs", got)
	}

	// A later solve reuses the finished shared vertex output via fast cache.
	atomic.StoreInt32(&branchRuns, 0)
	if _, err := solver.Solve(context.Background(), g); err != nil {
		t.Fatalf("follow-up solve: %v", err)
	}
	if got := atomic.LoadInt32(&sharedRuns); got != 1 {
		t.Fatalf("shared vertex must run once total, got %d", got)
	}
	// The surviving right branch was cached; the abandoned left branch
	// never committed, so it is executed exactly once on the follow-up.
	if got := atomic.LoadInt32(&branchRuns); got != 1 {
		t.Fatalf("only the previously abandoned branch should re-execute, got %d runs", got)
	}
}

func TestFullCancellationStopsWorkAndRestartsVertex(t *testing.T) {
	g1 := newGate()
	var runs int32
	exec := func(ctx context.Context, in []*Result) (*Output, error) {
		atomic.AddInt32(&runs, 1)
		return g1.blockingExec()(ctx, in)
	}
	op := &Op{ID: "only", Meta: "only", Exec: exec}
	g, err := Compile([]*Output{op.Out()})
	if err != nil {
		t.Fatalf("compile: %v", err)
	}
	solver := NewSolver(nil)
	vertex := g.Order()[0]

	ctx, cancel := context.WithCancel(context.Background())
	errCh := make(chan error, 1)
	go func() { _, err := solver.Solve(ctx, g); errCh <- err }()
	waitChan(t, g1.started, "first execution")

	cancel()
	select {
	case err := <-errCh:
		if !errors.Is(err, context.Canceled) {
			t.Fatalf("error = %v, want context.Canceled", err)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("canceled solve did not return")
	}
	waitFor(t, func() bool { return solver.WaiterCount(vertex) == 0 }, "waiter cleanup")

	// All waiters withdrew: the vertex restarts on a fresh request.
	g1.reset()
	done := make(chan struct{})
	go func() {
		_, err := solver.Solve(context.Background(), g)
		if err != nil {
			t.Errorf("restart solve: %v", err)
		}
		close(done)
	}()
	waitChan(t, g1.started, "restarted execution")
	close(g1.release)
	waitChan(t, done, "restart completion")
	if got := atomic.LoadInt32(&runs); got != 2 {
		t.Fatalf("vertex should execute twice after full cancel, got %d", got)
	}
}

// ---- provenance and concurrency ------------------------------------------

func TestProvenanceChainIsCompleteAndOrdered(t *testing.T) {
	src := &Op{ID: "src", Meta: "source", Exec: noopExec}
	mid := &Op{ID: "mid", Meta: "mid", Inputs: []*Output{src.Out()}, Exec: noopExec}
	left := &Op{ID: "left", Meta: "left", Inputs: []*Output{mid.Out()}, Exec: noopExec}
	right := &Op{ID: "right", Meta: "right", Inputs: []*Output{mid.Out()}, Exec: noopExec}
	root := &Op{ID: "root", Meta: "root", Inputs: []*Output{left.Out(), right.Out()}, Exec: noopExec}

	g, err := Compile([]*Output{root.Out()})
	if err != nil {
		t.Fatalf("compile: %v", err)
	}
	res, err := NewSolver(nil).Solve(context.Background(), g)
	if err != nil {
		t.Fatalf("solve: %v", err)
	}

	chain := res[0].Provenance
	// Input chains first (each ending at left/right), then the root key.
	if chain[len(chain)-1].Vertex.ID() != "root" {
		t.Fatalf("root provenance must be the final link, got %q", chain[len(chain)-1].Vertex.ID())
	}
	order := make([]string, len(chain))
	for i, key := range chain {
		order[i] = key.Vertex.ID()
		if key.Digest != key.Vertex.Digest() {
			t.Fatalf("provenance digest mismatch on %s", key.Vertex.ID())
		}
		if key.Level != LevelFast {
			t.Fatalf("first build must be fast-entry level, got %s", key.Level)
		}
	}
	// Diamond fan-in makes the shared mid link appear once per input path.
	wantPrefix := []string{"src", "mid", "left", "src", "mid", "right", "root"}
	if fmt.Sprint(order) != fmt.Sprint(wantPrefix) {
		t.Fatalf("provenance order = %v, want %v", order, wantPrefix)
	}
}

func TestConcurrentSolvesAreRaceSafeAndShareRuns(t *testing.T) {
	var runs int32
	shared := &Op{ID: "shared", Meta: "shared", Exec: countingExec(&runs)}
	left := &Op{ID: "left", Meta: "left", Inputs: []*Output{shared.Out()}, Exec: noopExec}
	right := &Op{ID: "right", Meta: "right", Inputs: []*Output{shared.Out()}, Exec: noopExec}

	g, err := Compile([]*Output{left.Out(), right.Out()})
	if err != nil {
		t.Fatalf("compile: %v", err)
	}
	solver := NewSolver(nil)

	const n = 32
	var wg sync.WaitGroup
	for i := 0; i < n; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			res, err := solver.Solve(context.Background(), g)
			if err != nil {
				t.Errorf("solve: %v", err)
				return
			}
			if len(res) != 2 || len(res[0].Provenance) == 0 {
				t.Errorf("malformed results: %+v", res)
			}
		}()
	}
	wg.Wait()

	// Every vertex runs once no matter how many concurrent solves arrive.
	if got := atomic.LoadInt32(&runs); got != 1 {
		t.Fatalf("shared vertex must run exactly once under %d solves, got %d", n, got)
	}
	if solver.Cache().Len() != len(g.Order()) {
		t.Fatalf("cache should hold one record per vertex")
	}
}
