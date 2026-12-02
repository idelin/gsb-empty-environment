package rca

import "time"

// FilteredEdge records an edge removed by the temporal causal filter.
type FilteredEdge struct {
	Caller          string
	Callee          string
	ReasonCode      string
	Reason          string
	CallerAnomalyAt time.Time
	CalleeAnomalyAt time.Time
}

// EdgeEvidence is one hop in an explainable evidence chain.
type EdgeEvidence struct {
	Caller      string
	Callee      string
	Traffic     float64
	RetryFactor float64
	// CausalWeight is Traffic * RetryFactor.
	CausalWeight float64
	// DownstreamError is the normalized error component of the callee.
	DownstreamError float64
	// TimeCausal reports whether the timestamp ordering passed the filter.
	TimeCausal bool
	// IntraSCC reports whether both endpoints belong to the same SCC.
	IntraSCC bool
}

// TimeMarker pairs a path node with its anomaly onset for evidence display.
type TimeMarker struct {
	NodeID    string
	AnomalyAt time.Time
}

// EvidenceChain is the human-readable causal support for a root cause.
type EvidenceChain struct {
	// StartNode is the latest-alerted upstream node from which the chain
	// starts; Path is the call-direction sequence StartNode -> ... -> Root.
	StartNode string
	Path      []string
	Hops      int
	Edges     []EdgeEvidence
	TimeOrder []TimeMarker
	// Change is the best decay-weighted change event on the root node.
	Change      *ChangeEvent
	ChangeDecay float64
	Notes       []string
}

// SCCInfo describes a condensed strong connected component.
type SCCInfo struct {
	ID      int
	Members []string
	Cyclic  bool
	RootID  string
	// WalkScore is the restarted-walk score of the SCC in the condensed DAG.
	WalkScore float64
}

// RootCause is one ranked root-cause candidate.
type RootCause struct {
	Rank       int
	NodeID     string
	Score      float64
	Confidence float64

	SCCID           int
	InCycle         bool
	PurePropagation bool

	Signals NodeSignals

	// Score decomposition, each component in [0,1].
	WalkScore       float64
	WalkNorm        float64
	IntrinsicScore  float64
	ChangeScore     float64
	TimeScore       float64
	ExplainFraction float64
	PenaltyFactor   float64

	TopChange *ChangeEvent
	Evidence  EvidenceChain
	Reasons   []string
}

// Stats summarises the executed analysis.
type Stats struct {
	NodeCount          int
	AnomalousCount     int
	EdgeCount          int
	SubgraphEdgeCount  int
	CausalEdgeCount    int
	FilteredEdgeCount  int
	SCCCount           int
	WalkIterations     int
	WalkConverged      bool
	CondensedWalkIter  int
	CondensedConverged bool
	Elapsed            time.Duration
}

// Result is the full attribution output.
type Result struct {
	Config        Config
	GeneratedAt   time.Time
	Ranked        []RootCause
	All           []RootCause
	SCCs          []SCCInfo
	FilteredEdges []FilteredEdge
	Warnings      []string
	Stats         Stats

	// scoreByNode exposes the final score for every anomalous node.
	scoreByNode map[string]float64
}

// Score returns the final root-cause score for a node ID and false when the
// node is not an anomalous candidate.
func (r *Result) Score(nodeID string) (float64, bool) {
	s, ok := r.scoreByNode[nodeID]
	return s, ok
}

// RootByID returns the ranked candidate for nodeID and false if absent.
func (r *Result) RootByID(nodeID string) (RootCause, bool) {
	for _, rc := range r.All {
		if rc.NodeID == nodeID {
			return rc, true
		}
	}
	return RootCause{}, false
}
