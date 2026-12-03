package affinitysched

import (
	"fmt"
	"sort"
)

type taskStatus int

const (
	stWaiting taskStatus = iota
	stReady
	stQueued
	stRunning
	stDone
)

type taskState struct {
	spec         *Task
	remaining    int
	retainRefs   int
	dependents   []*taskState
	depth        int
	height       int
	status       taskStatus
	readyAt      int64
	seq          int
	heapIdx      int
	waitDeadline int64
	waitNotified bool
	node         string
	queuedNode   string
	retainNode   string
	spilled      bool
	start        int64
	finish       int64
}

type nodeState struct {
	spec     *Node
	high     int64
	resident int64
	queue    []*taskState
	running  *taskState
	caps     map[string]struct{}
}

// build validates inputs, derives DAG geometry and initializes runtime state.
func (s *Scheduler) build() error {
	if len(s.taskSpecs) == 0 {
		return fmt.Errorf("affinitysched: no tasks given")
	}
	if len(s.nodeSpecs) == 0 {
		return fmt.Errorf("affinitysched: no nodes given")
	}

	s.orderedTasks = make([]*taskState, 0, len(s.taskSpecs))
	s.tasks = make(map[string]*taskState, len(s.taskSpecs))
	for i := range s.taskSpecs {
		t := &s.taskSpecs[i]
		if t.ID == "" {
			return fmt.Errorf("affinitysched: task %d has empty ID", i)
		}
		if _, dup := s.tasks[t.ID]; dup {
			return fmt.Errorf("affinitysched: duplicate task ID %q", t.ID)
		}
		if t.EstMemory < 0 {
			return fmt.Errorf("affinitysched: task %q has negative EstMemory", t.ID)
		}
		if t.OutputBytes < 0 {
			return fmt.Errorf("affinitysched: task %q has negative OutputBytes", t.ID)
		}
		if t.RunDuration < 0 {
			return fmt.Errorf("affinitysched: task %q has negative RunDuration", t.ID)
		}
		for _, in := range t.Inputs {
			if in.Size < 0 {
				return fmt.Errorf("affinitysched: task %q shard %q has negative size", t.ID, in.ShardID)
			}
		}
		st := &taskState{spec: t, heapIdx: -1}
		s.tasks[t.ID] = st
		s.orderedTasks = append(s.orderedTasks, st)
	}

	s.orderedNodes = make([]*nodeState, 0, len(s.nodeSpecs))
	s.nodes = make(map[string]*nodeState, len(s.nodeSpecs))
	for i := range s.nodeSpecs {
		n := &s.nodeSpecs[i]
		if n.ID == "" {
			return fmt.Errorf("affinitysched: node %d has empty ID", i)
		}
		if _, dup := s.nodes[n.ID]; dup {
			return fmt.Errorf("affinitysched: duplicate node ID %q", n.ID)
		}
		if n.MemoryLimit <= 0 {
			return fmt.Errorf("affinitysched: node %q has non-positive MemoryLimit", n.ID)
		}
		hw := n.HighWatermark
		if hw == 0 {
			hw = 0.8
		}
		if hw <= 0 || hw > 1 {
			return fmt.Errorf("affinitysched: node %q HighWatermark must be in (0,1]", n.ID)
		}
		ns := &nodeState{
			spec: n,
			high: int64(float64(n.MemoryLimit) * hw),
			caps: make(map[string]struct{}, len(n.Capabilities)),
		}
		for _, c := range n.Capabilities {
			ns.caps[c] = struct{}{}
		}
		s.nodes[n.ID] = ns
		s.orderedNodes = append(s.orderedNodes, ns)
	}
	sort.Slice(s.orderedNodes, func(i, j int) bool {
		return s.orderedNodes[i].spec.ID < s.orderedNodes[j].spec.ID
	})

	// Wire dependencies, rejecting unknown/duplicate/self edges.
	for _, st := range s.orderedTasks {
		seen := make(map[string]bool, len(st.spec.DependsOn))
		for _, depID := range st.spec.DependsOn {
			if depID == st.spec.ID {
				return fmt.Errorf("affinitysched: task %q depends on itself", st.spec.ID)
			}
			if seen[depID] {
				return fmt.Errorf("affinitysched: task %q lists duplicate dependency %q", st.spec.ID, depID)
			}
			seen[depID] = true
			dep, ok := s.tasks[depID]
			if !ok {
				return fmt.Errorf("affinitysched: task %q depends on unknown task %q", st.spec.ID, depID)
			}
			dep.dependents = append(dep.dependents, st)
			st.remaining++
			dep.retainRefs++
		}
	}

	// Kahn topological sort doubles as cycle detection.
	indeg := make(map[string]int, len(s.tasks))
	work := make([]*taskState, 0, len(s.tasks))
	for _, st := range s.orderedTasks {
		indeg[st.spec.ID] = len(st.spec.DependsOn)
		if indeg[st.spec.ID] == 0 {
			work = append(work, st)
		}
	}
	topo := make([]*taskState, 0, len(s.tasks))
	for len(work) > 0 {
		st := work[0]
		work = work[1:]
		topo = append(topo, st)
		for _, d := range st.dependents {
			indeg[d.spec.ID]--
			if indeg[d.spec.ID] == 0 {
				work = append(work, d)
			}
		}
	}
	if len(topo) != len(s.tasks) {
		return fmt.Errorf("affinitysched: dependency graph contains a cycle")
	}

	// Depth: longest path from a source. Computed in topological order.
	for _, st := range topo {
		for _, d := range st.dependents {
			if st.depth+1 > d.depth {
				d.depth = st.depth + 1
			}
		}
	}
	// Height: longest path to a sink. Computed in reverse topological order.
	for i := len(topo) - 1; i >= 0; i-- {
		st := topo[i]
		for _, d := range st.dependents {
			if d.height+1 > st.height {
				st.height = d.height + 1
			}
		}
	}

	// Every task must fit on at least one structurally compatible node.
	for _, st := range s.orderedTasks {
		placeable := false
		for _, n := range s.orderedNodes {
			if s.structurallyEligible(st, n) && n.spec.MemoryLimit >= st.spec.EstMemory {
				placeable = true
				break
			}
		}
		if !placeable {
			return fmt.Errorf("affinitysched: task %q fits on no node (capability or memory)", st.spec.ID)
		}
	}

	s.ready = make(readyHeap, 0, len(s.tasks))
	s.running = make(runningHeap, 0, len(s.nodes))
	s.stats.MaxResident = make(map[string]int64, len(s.nodes))
	s.stats.NodeTaskStarts = make(map[string]int, len(s.nodes))
	for _, st := range s.orderedTasks {
		if st.remaining == 0 {
			s.markReady(st)
		}
	}
	return nil
}

func (s *Scheduler) structurallyEligible(t *taskState, n *nodeState) bool {
	if t.spec.LockedNode != "" && t.spec.LockedNode != n.spec.ID {
		return false
	}
	for _, c := range t.spec.Capabilities {
		if _, ok := n.caps[c]; !ok {
			return false
		}
	}
	return true
}
