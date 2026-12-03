package fasttrack

import "testing"

type hbAccess struct {
	node     int
	thread   int
	variable int
	kind     AccessKind
}

type hbGraph struct {
	successors   [][]int
	predecessors [][]int
	eventByClock []map[uint64]int
	accesses     []hbAccess
}

func addEdge(successors, predecessors [][]int, from, to int) {
	successors[from] = append(successors[from], to)
	predecessors[to] = append(predecessors[to], from)
}

// buildHBGraph constructs an independent happens-before graph for a generated
// trace.  Edges model program order, lock release/acquire, fork/first-child-
// event, child-finish/join, barrier completion, and FIFO channel send/receive.
// It does not use either detector's race-state transitions.
func buildHBGraph(t *testing.T, threads int, events []testEvent) hbGraph {
	t.Helper()
	n := len(events)
	successors := make([][]int, n)
	predecessors := make([][]int, n)
	clockTracker := New(threads)
	last := make([]int, threads)
	for i := range last {
		last[i] = -1
	}
	forkNode := make([]int, threads)
	for i := range forkNode {
		forkNode[i] = -1
	}
	pendingBarrier := make([]int, threads)
	for i := range pendingBarrier {
		pendingBarrier[i] = -1
	}
	lastRelease := make(map[int]int)
	channelQueue := make(map[int][]int)
	barriers := make(map[int]map[int]int)
	eventByClock := make([]map[uint64]int, threads)
	for i := range eventByClock {
		eventByClock[i] = make(map[uint64]int)
	}

	var accesses []hbAccess
	for i, event := range events {
		thread := event.a
		if pendingBarrier[thread] >= 0 {
			addEdge(successors, predecessors, pendingBarrier[thread], i)
			pendingBarrier[thread] = -1
		}
		if last[thread] >= 0 {
			addEdge(successors, predecessors, last[thread], i)
		}
		if forkNode[thread] >= 0 {
			addEdge(successors, predecessors, forkNode[thread], i)
			forkNode[thread] = -1
		}

		switch event.op {
		case testRead, testWrite:
			kind := AccessRead
			if event.op == testWrite {
				kind = AccessWrite
			}
			accesses = append(accesses, hbAccess{
				node:     i,
				thread:   thread,
				variable: event.b,
				kind:     kind,
			})
		case testAcquire:
			if release, ok := lastRelease[event.b]; ok {
				addEdge(successors, predecessors, release, i)
			}
		case testRelease:
			lastRelease[event.b] = i
		case testFork:
			forkNode[event.b] = i
		case testJoin:
			if last[event.b] >= 0 {
				addEdge(successors, predecessors, last[event.b], i)
			}
		case testBarrier:
			waiting := barriers[event.b]
			if waiting == nil {
				waiting = make(map[int]int)
				barriers[event.b] = waiting
			}
			waiting[thread] = i
			if len(waiting) == event.c {
				for participant, arrival := range waiting {
					if arrival != i {
						addEdge(successors, predecessors, arrival, i)
					}
					pendingBarrier[participant] = i
				}
				barriers[event.b] = make(map[int]int)
			}
		case testSend:
			channelQueue[event.b] = append(channelQueue[event.b], i)
		case testReceive:
			queue := channelQueue[event.b]
			if len(queue) > 0 {
				addEdge(successors, predecessors, queue[0], i)
				channelQueue[event.b] = queue[1:]
			}
		}

		replayEvent(t, clockTracker, event, i)
		clock := clockTracker.ThreadClock(thread)
		eventByClock[thread][clock[thread]] = i
		last[thread] = i
	}

	return hbGraph{
		successors:   successors,
		predecessors: predecessors,
		eventByClock: eventByClock,
		accesses:     accesses,
	}
}

func (g *hbGraph) ancestors(node int) map[int]struct{} {
	seen := map[int]struct{}{node: {}}
	stack := []int{node}
	for len(stack) > 0 {
		current := stack[len(stack)-1]
		stack = stack[:len(stack)-1]
		for _, predecessor := range g.predecessors[current] {
			if _, exists := seen[predecessor]; !exists {
				seen[predecessor] = struct{}{}
				stack = append(stack, predecessor)
			}
		}
	}
	return seen
}

func TestFastTrackAgainstHappensBeforeGraph(t *testing.T) {
	const (
		seeds        = 300
		threads      = 5
		variables    = 7
		locks        = 4
		targetEvents = 180
	)
	for seed := int64(0); seed < seeds; seed++ {
		events := generateTrace(seed, threads, variables, locks, targetEvents)
		fast := New(threads)
		results := replayTrace(t, fast, events)
		graph := buildHBGraph(t, threads, events)

		trueRaceVariables := make(map[int]struct{})
		for i := 0; i < len(graph.accesses); i++ {
			left := graph.accesses[i]
			for j := i + 1; j < len(graph.accesses); j++ {
				right := graph.accesses[j]
				if left.variable != right.variable {
					continue
				}
				if left.kind != AccessWrite && right.kind != AccessWrite {
					continue
				}
				if _, ordered := graph.ancestors(right.node)[left.node]; ordered {
					continue
				}
				if _, ordered := graph.ancestors(left.node)[right.node]; ordered {
					continue
				}
				trueRaceVariables[left.variable] = struct{}{}
			}
		}

		reportedRaceVariables := make(map[int]struct{})
		for node, race := range results {
			if race == nil {
				continue
			}
			reportedRaceVariables[race.Variable] = struct{}{}
			currentAncestors := graph.ancestors(node)
			for _, conflict := range race.Conflicts {
				priorNode, ok := graph.eventByClock[conflict.Thread][conflict.Clock]
				if !ok {
					t.Fatalf("seed %d node %d: conflict clock has no event: %+v", seed, node, conflict)
				}
				if _, ordered := currentAncestors[priorNode]; ordered {
					t.Fatalf("seed %d node %d %s: false-positive conflict %+v; prior node %d is happens-before current",
						seed, node, events[node], conflict, priorNode)
				}
			}
		}

		if len(trueRaceVariables) != len(reportedRaceVariables) {
			t.Fatalf("seed %d: race variable sets differ: true=%v reported=%v",
				seed, trueRaceVariables, reportedRaceVariables)
		}
		for variable := range trueRaceVariables {
			if _, reported := reportedRaceVariables[variable]; !reported {
				t.Fatalf("seed %d: missed race on variable %d", seed, variable)
			}
		}
	}
}
