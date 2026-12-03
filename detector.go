package wfg

// Detector runs the global WFG analysis pipeline against a Collector:
// snapshot + ghost eviction, graph construction, Tarjan SCC, elementary cycle
// enumeration and deterministic victim arbitration.
type Detector struct {
	collector *Collector
}

// NewDetector creates a detector bound to collector.
func NewDetector(c *Collector) *Detector {
	return &Detector{collector: c}
}

// SCCReport describes one SCC and the indices (into Report.Cycles) of the
// elementary cycles it contains.
type SCCReport struct {
	Index        int
	Nodes        []TxnID
	Cyclic       bool
	CycleIndices []int
}

// Report is the immutable, deterministic result of one detection pass.
type Report struct {
	Edges   []Edge
	Nodes   []TxnID
	SCCs    []SCCReport
	Cycles  []Cycle
	Victims []Victim
	Txns    map[TxnID]TxnInfo
	Drops   DropStats
}

// HasDeadlock reports whether at least one elementary cycle was detected.
func (r *Report) HasDeadlock() bool {
	return len(r.Cycles) > 0
}

// VictimIDs returns the selected victim transaction IDs in ranking order.
func (r *Report) VictimIDs() []TxnID {
	ids := make([]TxnID, 0, len(r.Victims))
	for _, v := range r.Victims {
		ids = append(ids, v.ID)
	}
	return ids
}

// Detect takes a compacted snapshot of the collector (auto-evicting terminal
// residuals and stale generations), builds the graph and runs the full
// detection and arbitration pipeline.
func (d *Detector) Detect() *Report {
	snap := d.collector.Snapshot()
	graph := BuildGraph(snap)
	sccs := graph.TarjanSCC()
	cycles := graph.EnumerateCycles()
	victims := ResolveVictims(cycles, snap.Txns)

	sccOf := make(map[TxnID]int, len(graph.Nodes))
	sccReports := make([]SCCReport, 0, len(sccs))
	for i, scc := range sccs {
		for _, id := range scc.Nodes {
			sccOf[id] = i
		}
		sccReports = append(sccReports, SCCReport{
			Index:  i,
			Nodes:  scc.Nodes,
			Cyclic: scc.Cyclic,
		})
	}
	for ci, cycle := range cycles {
		if si, ok := sccOf[cycle.Nodes[0]]; ok {
			sccReports[si].CycleIndices = append(sccReports[si].CycleIndices, ci)
		}
	}

	return &Report{
		Edges:   snap.Edges,
		Nodes:   graph.Nodes,
		SCCs:    sccReports,
		Cycles:  cycles,
		Victims: victims,
		Txns:    snap.Txns,
		Drops:   snap.Drop,
	}
}
