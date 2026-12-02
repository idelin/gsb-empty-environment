package scheduler

import (
	"container/heap"
	"fmt"
	"sort"
	"strings"
	"time"
)

// Graph is the validated and deduplicated DAG adjacency representation.
type Graph struct {
	Nodes map[string]Node
	Order []string
	Preds map[string][]string
	Succs map[string][]string
}

// NodeTiming contains CPM times and slack for one node.
type NodeTiming struct {
	EarliestStart  time.Duration
	EarliestFinish time.Duration
	LatestStart    time.Duration
	LatestFinish   time.Duration
	Slack          time.Duration
	Critical       bool
}

// Analysis is the forward/backward CPM result.
type Analysis struct {
	Order        []string
	Timing       map[string]NodeTiming
	CriticalPath []string
	Duration     time.Duration
}

type stringHeap []string

func (h stringHeap) Len() int           { return len(h) }
func (h stringHeap) Less(i, j int) bool { return h[i] < h[j] }
func (h stringHeap) Swap(i, j int)      { h[i], h[j] = h[j], h[i] }
func (h *stringHeap) Push(x any)        { *h = append(*h, x.(string)) }
func (h *stringHeap) Pop() any {
	old := *h
	n := len(old)
	id := old[n-1]
	*h = old[:n-1]
	return id
}

// Validate checks identifiers, resource values, endpoints and acyclicity.
// Duplicate edges are treated as one dependency.
func Validate(dag DAG) (*Graph, error) {
	if len(dag.Nodes) == 0 {
		return nil, fmt.Errorf("%w: at least one node is required", ErrInvalidDAG)
	}

	graph := &Graph{
		Nodes: make(map[string]Node, len(dag.Nodes)),
		Preds: make(map[string][]string, len(dag.Nodes)),
		Succs: make(map[string][]string, len(dag.Nodes)),
	}

	for _, node := range dag.Nodes {
		if node.ID == "" {
			return nil, fmt.Errorf("%w: node has empty ID", ErrInvalidDAG)
		}
		if _, exists := graph.Nodes[node.ID]; exists {
			return nil, fmt.Errorf("%w: duplicate node ID %q", ErrDuplicateNode, node.ID)
		}
		if node.Duration < 0 {
			return nil, fmt.Errorf("%w: node %q has negative duration %s", ErrInvalidDAG, node.ID, node.Duration)
		}
		if !node.Requirements.NonNegative() {
			return nil, fmt.Errorf("%w: node %q has negative resources %s", ErrInvalidDAG, node.ID, node.Requirements)
		}
		graph.Nodes[node.ID] = node
		graph.Preds[node.ID] = nil
		graph.Succs[node.ID] = nil
	}

	seenEdges := make(map[[2]string]struct{}, len(dag.Edges))
	for _, edge := range dag.Edges {
		if edge.From == "" || edge.To == "" {
			return nil, fmt.Errorf("%w: edge has empty endpoint", ErrInvalidDAG)
		}
		if _, ok := graph.Nodes[edge.From]; !ok {
			return nil, fmt.Errorf("%w: edge references unknown source %q", ErrUnknownNode, edge.From)
		}
		if _, ok := graph.Nodes[edge.To]; !ok {
			return nil, fmt.Errorf("%w: edge references unknown destination %q", ErrUnknownNode, edge.To)
		}
		if edge.From == edge.To {
			return nil, fmt.Errorf("%w: self-loop on node %q", ErrCycle, edge.From)
		}
		key := [2]string{edge.From, edge.To}
		if _, exists := seenEdges[key]; exists {
			continue
		}
		seenEdges[key] = struct{}{}
		graph.Succs[edge.From] = append(graph.Succs[edge.From], edge.To)
		graph.Preds[edge.To] = append(graph.Preds[edge.To], edge.From)
	}

	for id := range graph.Nodes {
		sort.Strings(graph.Succs[id])
		sort.Strings(graph.Preds[id])
	}

	indegree := make(map[string]int, len(graph.Nodes))
	ready := &stringHeap{}
	heap.Init(ready)
	for id := range graph.Nodes {
		indegree[id] = len(graph.Preds[id])
		if indegree[id] == 0 {
			heap.Push(ready, id)
		}
	}

	for ready.Len() > 0 {
		id := heap.Pop(ready).(string)
		graph.Order = append(graph.Order, id)
		for _, successor := range graph.Succs[id] {
			indegree[successor]--
			if indegree[successor] == 0 {
				heap.Push(ready, successor)
			}
		}
	}

	if len(graph.Order) != len(graph.Nodes) {
		remaining := make([]string, 0, len(graph.Nodes)-len(graph.Order))
		for id := range graph.Nodes {
			if indegree[id] > 0 {
				remaining = append(remaining, id)
			}
		}
		sort.Strings(remaining)
		return nil, fmt.Errorf("%w: %d node(s) remain in cyclic component: %s",
			ErrCycle, len(remaining), strings.Join(remaining, ", "))
	}

	return graph, nil
}

// Analyze validates the DAG and computes CPM earliest/latest times, slack and
// one deterministic critical path.
func Analyze(dag DAG) (*Analysis, error) {
	graph, err := Validate(dag)
	if err != nil {
		return nil, err
	}
	return analyzeGraph(graph), nil
}

func analyzeGraph(graph *Graph) *Analysis {
	analysis := &Analysis{
		Order:  append([]string(nil), graph.Order...),
		Timing: make(map[string]NodeTiming, len(graph.Order)),
	}

	earliestStart := make(map[string]time.Duration, len(graph.Order))
	earliestFinish := make(map[string]time.Duration, len(graph.Order))

	for _, id := range graph.Order {
		var start time.Duration
		for _, predecessor := range graph.Preds[id] {
			if finish := earliestFinish[predecessor]; finish > start {
				start = finish
			}
		}
		finish := start + graph.Nodes[id].Duration
		earliestStart[id] = start
		earliestFinish[id] = finish
		analysis.Timing[id] = NodeTiming{
			EarliestStart:  start,
			EarliestFinish: finish,
		}
		if finish > analysis.Duration {
			analysis.Duration = finish
		}
	}

	latestStart := make(map[string]time.Duration, len(graph.Order))
	latestFinish := make(map[string]time.Duration, len(graph.Order))

	for index := len(graph.Order) - 1; index >= 0; index-- {
		id := graph.Order[index]
		finish := analysis.Duration
		for _, successor := range graph.Succs[id] {
			if start := latestStart[successor]; start < finish {
				finish = start
			}
		}
		start := finish - graph.Nodes[id].Duration
		latestStart[id] = start
		latestFinish[id] = finish

		timing := analysis.Timing[id]
		timing.LatestStart = start
		timing.LatestFinish = finish
		timing.Slack = start - earliestStart[id]
		timing.Critical = timing.Slack == 0
		analysis.Timing[id] = timing
	}

	var pathStart string
	for _, id := range graph.Order {
		timing := analysis.Timing[id]
		if timing.Critical && timing.EarliestStart == 0 {
			pathStart = id
			break
		}
	}

	current := pathStart
	for current != "" {
		analysis.CriticalPath = append(analysis.CriticalPath, current)
		var next string
		for _, successor := range graph.Succs[current] {
			timing := analysis.Timing[successor]
			if timing.Critical && timing.EarliestStart == analysis.Timing[current].EarliestFinish {
				next = successor
				break
			}
		}
		if next == "" {
			break
		}
		current = next
	}

	return analysis
}
