package fasttrack

import (
	"fmt"
	"math/rand"
	"sort"
	"testing"
)

type testOp uint8

const (
	testRead testOp = iota
	testWrite
	testAcquire
	testRelease
	testFork
	testJoin
	testBarrier
	testSend
	testReceive
	testFinish
)

type testEvent struct {
	op      testOp
	a, b, c int
}

func (e testEvent) String() string {
	switch e.op {
	case testRead:
		return fmt.Sprintf("read(t=%d,x=%d)", e.a, e.b)
	case testWrite:
		return fmt.Sprintf("write(t=%d,x=%d)", e.a, e.b)
	case testAcquire:
		return fmt.Sprintf("acquire(t=%d,m=%d)", e.a, e.b)
	case testRelease:
		return fmt.Sprintf("release(t=%d,m=%d)", e.a, e.b)
	case testFork:
		return fmt.Sprintf("fork(t=%d,u=%d)", e.a, e.b)
	case testJoin:
		return fmt.Sprintf("join(t=%d,u=%d)", e.a, e.b)
	case testBarrier:
		return fmt.Sprintf("barrier(t=%d,b=%d,n=%d)", e.a, e.b, e.c)
	case testSend:
		return fmt.Sprintf("send(t=%d,ch=%d)", e.a, e.b)
	case testReceive:
		return fmt.Sprintf("receive(t=%d,ch=%d)", e.a, e.b)
	case testFinish:
		return fmt.Sprintf("finish(t=%d)", e.a)
	default:
		return "unknown"
	}
}

type traceGenerator struct {
	r *rand.Rand

	threads int
	vars    int
	locks   int
	events  []testEvent

	live      []bool
	finished  []bool
	parent    []int
	joined    []bool
	held      [][]int
	lockOwner []int

	nextThread  int
	nextBarrier int
	nextChannel int
}

func newTraceGenerator(r *rand.Rand, threads, vars, locks int) *traceGenerator {
	g := &traceGenerator{
		r:         r,
		threads:   threads,
		vars:      vars,
		locks:     locks,
		live:      make([]bool, threads),
		finished:  make([]bool, threads),
		parent:    make([]int, threads),
		joined:    make([]bool, threads),
		held:      make([][]int, threads),
		lockOwner: make([]int, locks),
	}
	for i := range g.parent {
		g.parent[i] = -1
	}
	for i := range g.lockOwner {
		g.lockOwner[i] = -1
	}
	g.live[0] = true
	g.nextThread = 1
	return g
}

func (g *traceGenerator) liveThreads() []int {
	live := make([]int, 0, g.threads)
	for thread, isLive := range g.live {
		if isLive {
			live = append(live, thread)
		}
	}
	return live
}

func (g *traceGenerator) freeLock() int {
	for lock, owner := range g.lockOwner {
		if owner < 0 {
			return lock
		}
	}
	return -1
}

func (g *traceGenerator) add(event testEvent) {
	g.events = append(g.events, event)
}

func (g *traceGenerator) acquire(thread int) bool {
	lock := g.freeLock()
	if lock < 0 {
		return false
	}
	g.lockOwner[lock] = thread
	g.held[thread] = append(g.held[thread], lock)
	g.add(testEvent{op: testAcquire, a: thread, b: lock})
	return true
}

func (g *traceGenerator) release(thread int) bool {
	held := g.held[thread]
	if len(held) == 0 {
		return false
	}
	index := g.r.Intn(len(held))
	lock := held[index]
	held[index] = held[len(held)-1]
	g.held[thread] = held[:len(held)-1]
	g.lockOwner[lock] = -1
	g.add(testEvent{op: testRelease, a: thread, b: lock})
	return true
}

func (g *traceGenerator) joinableChildren() [][2]int {
	pairs := make([][2]int, 0, g.threads)
	for child := 1; child < g.threads; child++ {
		parent := g.parent[child]
		if parent >= 0 && g.finished[child] && !g.joined[child] && g.live[parent] {
			pairs = append(pairs, [2]int{parent, child})
		}
	}
	return pairs
}

func (g *traceGenerator) step() {
	live := g.liveThreads()
	if len(live) == 0 {
		return
	}
	thread := live[g.r.Intn(len(live))]

	// Make forks and joins likely enough to exercise their synchronization
	// without preventing ordinary shared-memory traffic.
	if g.nextThread < g.threads && g.r.Intn(100) < 8 {
		child := g.nextThread
		g.nextThread++
		g.live[child] = true
		g.parent[child] = thread
		g.add(testEvent{op: testFork, a: thread, b: child})
		return
	}
	if joins := g.joinableChildren(); len(joins) > 0 && g.r.Intn(100) < 18 {
		pair := joins[g.r.Intn(len(joins))]
		g.joined[pair[1]] = true
		g.add(testEvent{op: testJoin, a: pair[0], b: pair[1]})
		return
	}

	switch choice := g.r.Intn(100); {
	case choice < 57:
		variable := g.r.Intn(g.vars)
		if g.r.Intn(100) < 45 {
			variable = 0 // Keep one hot location for dense conflict coverage.
		}
		op := testRead
		if g.r.Intn(100) < 50 {
			op = testWrite
		}
		g.add(testEvent{op: op, a: thread, b: variable})
	case choice < 72:
		if g.r.Intn(2) == 0 {
			if !g.acquire(thread) {
				g.release(thread)
			}
		} else if !g.release(thread) {
			g.acquire(thread)
		}
	case choice < 80:
		if len(live) >= 2 {
			g.barrier(live)
		}
	case choice < 87:
		if len(live) >= 2 {
			g.channel(live)
		}
	case choice < 94:
		if len(live) > 1 && len(g.held[thread]) == 0 {
			g.live[thread] = false
			g.finished[thread] = true
			g.add(testEvent{op: testFinish, a: thread})
		}
	default:
		// A redundant access keeps the event stream moving when the chosen
		// operation is unavailable.
		g.add(testEvent{op: testRead, a: thread, b: g.r.Intn(g.vars)})
	}
}

func (g *traceGenerator) barrier(live []int) {
	count := 2 + g.r.Intn(2)
	if count > len(live) {
		count = len(live)
	}
	chosen := append([]int(nil), live...)
	g.r.Shuffle(len(chosen), func(i, j int) {
		chosen[i], chosen[j] = chosen[j], chosen[i]
	})
	barrier := g.nextBarrier
	g.nextBarrier++
	for _, thread := range chosen[:count] {
		g.add(testEvent{op: testBarrier, a: thread, b: barrier, c: count})
	}
}

func (g *traceGenerator) channel(live []int) {
	sender := live[g.r.Intn(len(live))]
	receiver := sender
	for receiver == sender {
		receiver = live[g.r.Intn(len(live))]
	}
	channel := g.nextChannel
	g.nextChannel++
	g.add(testEvent{op: testSend, a: sender, b: channel})
	g.add(testEvent{op: testReceive, a: receiver, b: channel})
}

func (g *traceGenerator) finish() {
	for thread := range g.live {
		if !g.live[thread] {
			continue
		}
		for len(g.held[thread]) > 0 {
			g.release(thread)
		}
		g.live[thread] = false
		g.finished[thread] = true
		g.add(testEvent{op: testFinish, a: thread})
	}
}

func generateTrace(seed int64, threads, vars, locks, targetEvents int) []testEvent {
	r := rand.New(rand.NewSource(seed))
	g := newTraceGenerator(r, threads, vars, locks)
	for len(g.events) < targetEvents {
		g.step()
	}
	// Drain locks and finish all live threads so every trace is well formed.
	for thread := range g.live {
		if g.live[thread] {
			for len(g.held[thread]) > 0 {
				g.release(thread)
			}
		}
	}
	g.finish()
	return g.events
}

func replayTrace(t *testing.T, analyzer Analyzer, events []testEvent) []*Race {
	t.Helper()
	results := make([]*Race, len(events))
	for i, event := range events {
		results[i] = replayEvent(t, analyzer, event, i)
	}
	return results
}

func replayEvent(t *testing.T, analyzer Analyzer, event testEvent, index int) *Race {
	t.Helper()
	switch event.op {
	case testRead:
		return analyzer.Read(event.a, event.b)
	case testWrite:
		return analyzer.Write(event.a, event.b)
	case testAcquire:
		if err := analyzer.Acquire(event.a, event.b); err != nil {
			t.Fatalf("event %d %s: %v", index, event, err)
		}
	case testRelease:
		if err := analyzer.Release(event.a, event.b); err != nil {
			t.Fatalf("event %d %s: %v", index, event, err)
		}
	case testFork:
		if err := analyzer.Fork(event.a, event.b); err != nil {
			t.Fatalf("event %d %s: %v", index, event, err)
		}
	case testJoin:
		if err := analyzer.Join(event.a, event.b); err != nil {
			t.Fatalf("event %d %s: %v", index, event, err)
		}
	case testBarrier:
		if err := analyzer.Barrier(event.a, event.b, event.c); err != nil {
			t.Fatalf("event %d %s: %v", index, event, err)
		}
	case testSend:
		if err := analyzer.Send(event.a, event.b); err != nil {
			t.Fatalf("event %d %s: %v", index, event, err)
		}
	case testReceive:
		if err := analyzer.Receive(event.a, event.b); err != nil {
			t.Fatalf("event %d %s: %v", index, event, err)
		}
	case testFinish:
		if err := analyzer.Finish(event.a); err != nil {
			t.Fatalf("event %d %s: %v", index, event, err)
		}
	}
	return nil
}

func normalizedConflicts(conflicts []Conflict) []Conflict {
	result := append([]Conflict(nil), conflicts...)
	sort.Slice(result, func(i, j int) bool {
		if result[i].Kind != result[j].Kind {
			return result[i].Kind < result[j].Kind
		}
		if result[i].Thread != result[j].Thread {
			return result[i].Thread < result[j].Thread
		}
		return result[i].Clock < result[j].Clock
	})
	return result
}

func equalRace(left, right *Race) bool {
	if left == nil || right == nil {
		return left == nil && right == nil
	}
	if left.Variable != right.Variable || left.Kind != right.Kind ||
		left.Thread != right.Thread || left.Clock != right.Clock ||
		len(left.Conflicts) != len(right.Conflicts) {
		return false
	}
	lc := normalizedConflicts(left.Conflicts)
	rc := normalizedConflicts(right.Conflicts)
	for i := range lc {
		if lc[i] != rc[i] {
			return false
		}
	}
	return true
}

func addStats(destination *Stats, source Stats) {
	destination.Reads += source.Reads
	destination.Writes += source.Writes
	destination.ReadSameEpoch += source.ReadSameEpoch
	destination.ReadExclusive += source.ReadExclusive
	destination.ReadSharedEpoch += source.ReadSharedEpoch
	destination.ReadFromWrite += source.ReadFromWrite
	destination.ReadVector += source.ReadVector
	destination.ReadInflations += source.ReadInflations
	destination.WriteSameEpoch += source.WriteSameEpoch
	destination.WriteExclusive += source.WriteExclusive
	destination.WriteSharedEpoch += source.WriteSharedEpoch
	destination.WriteSharedVector += source.WriteSharedVector
	destination.ReadShrinks += source.ReadShrinks
	destination.Races += source.Races
}

func TestRandomizedDifferentialAgainstDjit(t *testing.T) {
	const (
		seeds        = 12000
		threads      = 5
		variables    = 8
		locks        = 4
		targetEvents = 1000
	)

	var totalRaces int
	var totalEvents int
	var aggregate Stats
	for seed := int64(0); seed < seeds; seed++ {
		events := generateTrace(seed, threads, variables, locks, targetEvents)
		fast := New(threads)
		djit := NewDjit(threads)
		fastResults := replayTrace(t, fast, events)
		djitResults := replayTrace(t, djit, events)
		totalEvents += len(events)

		for i := range events {
			if !equalRace(fastResults[i], djitResults[i]) {
				t.Fatalf("seed %d event %d %s: FastTrack=%v Djit+=%v",
					seed, i, events[i], fastResults[i], djitResults[i])
			}
			if fastResults[i] != nil {
				totalRaces++
			}
		}
		if len(fast.Races()) != len(djit.Races()) {
			t.Fatalf("seed %d: accumulated race count differs: %d vs %d",
				seed, len(fast.Races()), len(djit.Races()))
		}
		addStats(&aggregate, fast.Stats())
	}
	if totalRaces == 0 {
		t.Fatal("random workload produced no races; differential test is vacuous")
	}
	t.Logf("checked %d events, %d race reports, %d seeds", totalEvents, totalRaces, seeds)

	// Across the whole random corpus both compact and adaptive representations
	// must be exercised; individual traces are too small or too synchronized to
	// guarantee every path.
	if aggregate.ReadInflations == 0 || aggregate.ReadShrinks == 0 ||
		aggregate.ReadSameEpoch == 0 || aggregate.ReadVector == 0 ||
		aggregate.WriteSameEpoch == 0 || aggregate.WriteExclusive == 0 ||
		aggregate.WriteSharedEpoch == 0 || aggregate.WriteSharedVector == 0 {
		t.Fatalf("random workload did not exercise all FastTrack paths: %+v", aggregate)
	}
}
