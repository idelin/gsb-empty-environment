package rca

import (
	"errors"
	"fmt"
	"math"
	"sort"
	"time"
)

// causalEdge is an edge that participates in causal scoring after filtering.
type causalEdge struct {
	Caller      string
	Callee      string
	Traffic     float64
	RetryFactor float64
	Weight      float64
	TimeCausal  bool
}

// weightedEdge is a walk-transition edge with its causal weight.
type weightedEdge struct {
	To     string
	Weight float64
}

// analyzer holds the immutable prepared state for one Analyze run.
type analyzer struct {
	cfg               Config
	graph             *Graph
	now               time.Time
	nodeByID          map[string]Node
	allIDs            []string
	signals           map[string]NodeSignals
	anomIDs           []string
	anomSet           map[string]bool
	sortedEdges       []Edge
	subEdges          []causalEdge
	causal            []causalEdge
	causalAdj         map[string][]weightedEdge
	hopEdge           map[[2]string]causalEdge
	sccs              []SCC
	sccOf             map[string]int
	filtered          []FilteredEdge
	walkScore         map[string]float64
	sccWalk           map[int]float64
	explain           map[string]float64
	earliest          time.Time
	condWalkSteps     int
	condWalkConverged bool
}

// Analyze runs the full attribution pipeline and returns the deterministic
// Top-K root-cause ranking. A nil config uses DefaultConfig.
func Analyze(graph *Graph, cfg *Config) (*Result, error) {
	if graph == nil {
		return nil, errors.New("rca: Analyze requires a non-nil *Graph")
	}
	c := DefaultConfig()
	if cfg != nil {
		c = *cfg
	}
	c = c.withDefaults()
	now := time.Now()
	if !c.Now.IsZero() {
		now = c.Now
	}
	started := time.Now()

	a := &analyzer{
		cfg:       c,
		graph:     graph,
		now:       now,
		nodeByID:  make(map[string]Node),
		signals:   make(map[string]NodeSignals),
		anomSet:   make(map[string]bool),
		causalAdj: make(map[string][]weightedEdge),
		hopEdge:   make(map[[2]string]causalEdge),
		sccOf:     make(map[string]int),
		walkScore: make(map[string]float64),
		sccWalk:   make(map[int]float64),
		explain:   make(map[string]float64),
	}

	res := &Result{
		Config:      c,
		GeneratedAt: time.Now(),
		scoreByNode: make(map[string]float64),
	}

	if err := a.indexNodes(res); err != nil {
		return nil, err
	}
	a.computeSignals()
	a.selectAnomalous()

	res.Stats.NodeCount = len(a.allIDs)
	res.Stats.AnomalousCount = len(a.anomIDs)
	res.Stats.EdgeCount = len(graph.Edges)

	if len(a.anomIDs) == 0 {
		res.Warnings = append(res.Warnings, "no anomalous nodes detected; ranking is empty")
		res.Stats.Elapsed = time.Since(started)
		return res, nil
	}

	a.buildSubgraph()
	a.applyTemporalFilter(res)
	a.buildCausalGraph()
	a.runNodeWalk(res)
	a.runSCCWalk()
	a.computeExplanation()
	a.findEarliest()

	candidates := a.scoreCandidates()
	sortCandidates(candidates)

	totalScore := 0.0
	for i := range candidates {
		candidates[i].Rank = i + 1
		totalScore += candidates[i].Score
	}
	for i := range candidates {
		if totalScore > 0 {
			candidates[i].Confidence = candidates[i].Score / totalScore
		}
		candidates[i].Evidence = a.buildEvidence(candidates[i].NodeID, candidates[i])
		candidates[i].Reasons = buildReasons(a.cfg, candidates[i], a.sccFor(candidates[i].NodeID))
		res.scoreByNode[candidates[i].NodeID] = candidates[i].Score
	}

	res.All = candidates
	topK := c.TopK
	if topK > len(candidates) {
		topK = len(candidates)
	}
	if topK < 0 {
		topK = len(candidates)
	}
	res.Ranked = make([]RootCause, topK)
	copy(res.Ranked, candidates[:topK])

	a.buildSCCInfo(candidates, res)
	res.FilteredEdges = a.filtered
	res.Stats.SubgraphEdgeCount = len(a.subEdges)
	res.Stats.CausalEdgeCount = len(a.causal)
	res.Stats.FilteredEdgeCount = len(a.filtered)
	res.Stats.SCCCount = len(a.sccs)
	res.Stats.Elapsed = time.Since(started)

	return res, nil
}

// warnings is accumulated by indexNodes for implicit endpoints.
func (a *analyzer) indexNodes(res *Result) error {
	for _, n := range a.graph.Nodes {
		if n.ID == "" {
			return errors.New("rca: node with empty ID")
		}
		if _, dup := a.nodeByID[n.ID]; dup {
			return fmt.Errorf("rca: duplicate node ID %q", n.ID)
		}
		a.nodeByID[n.ID] = n
	}

	edges := append([]Edge(nil), a.graph.Edges...)
	sort.SliceStable(edges, func(i, j int) bool {
		if edges[i].Caller != edges[j].Caller {
			return edges[i].Caller < edges[j].Caller
		}
		return edges[i].Callee < edges[j].Callee
	})
	a.sortedEdges = edges

	for _, e := range edges {
		if e.Caller == "" || e.Callee == "" {
			return errors.New("rca: edge with empty caller or callee ID")
		}
		if _, ok := a.nodeByID[e.Caller]; !ok {
			a.nodeByID[e.Caller] = Node{ID: e.Caller}
			res.Warnings = append(res.Warnings, fmt.Sprintf("edge %s->%s references undeclared node %q; added as neutral node", e.Caller, e.Callee, e.Caller))
		}
		if _, ok := a.nodeByID[e.Callee]; !ok {
			a.nodeByID[e.Callee] = Node{ID: e.Callee}
			res.Warnings = append(res.Warnings, fmt.Sprintf("edge %s->%s references undeclared node %q; added as neutral node", e.Caller, e.Callee, e.Callee))
		}
	}

	a.allIDs = make([]string, 0, len(a.nodeByID))
	for id := range a.nodeByID {
		a.allIDs = append(a.allIDs, id)
	}
	sort.Strings(a.allIDs)
	return nil
}

func (a *analyzer) computeSignals() {
	for _, id := range a.allIDs {
		a.signals[id] = computeSignals(a.nodeByID[id], a.cfg)
	}
}

func (a *analyzer) selectAnomalous() {
	for _, id := range a.allIDs {
		n := a.nodeByID[id]
		if a.signals[id].Severity > 0 || !n.AnomalyAt.IsZero() {
			a.anomSet[id] = true
			a.anomIDs = append(a.anomIDs, id)
		}
	}
	sort.Strings(a.anomIDs)
}

func edgeWeight(e Edge) float64 {
	traffic := e.Traffic
	if traffic <= 0 {
		traffic = 1
	}
	retry := e.RetryFactor
	if retry <= 0 {
		retry = 1
	}
	if retry < 1 {
		retry = 1
	}
	return traffic * retry
}

func (a *analyzer) buildSubgraph() {
	adjSet := make(map[string]map[string]struct{})
	selfLoop := make(map[string]bool)
	for _, e := range a.sortedEdges {
		if !a.anomSet[e.Caller] || !a.anomSet[e.Callee] {
			continue
		}
		ce := causalEdge{
			Caller:      e.Caller,
			Callee:      e.Callee,
			Traffic:     e.Traffic,
			RetryFactor: e.RetryFactor,
			Weight:      edgeWeight(e),
		}
		if ce.Traffic <= 0 {
			ce.Traffic = 1
		}
		if ce.RetryFactor <= 0 {
			ce.RetryFactor = 1
		}
		a.subEdges = append(a.subEdges, ce)
		if e.Caller == e.Callee {
			selfLoop[e.Caller] = true
		}
		if adjSet[e.Caller] == nil {
			adjSet[e.Caller] = make(map[string]struct{})
		}
		adjSet[e.Caller][e.Callee] = struct{}{}
	}

	subAdj := make(map[string][]string, len(adjSet))
	for u, targets := range adjSet {
		list := make([]string, 0, len(targets))
		for v := range targets {
			list = append(list, v)
		}
		sort.Strings(list)
		subAdj[u] = list
	}
	a.sccs = tarjanSCC(a.anomIDs, subAdj, selfLoop)
	for _, s := range a.sccs {
		for _, m := range s.Members {
			a.sccOf[m] = s.ID
		}
	}
}

// temporalVerdict implements the causal timestamp filter for an edge
// Caller(upstream alert) -> Callee(downstream dependency).
func temporalVerdict(callerAt, calleeAt time.Time, tolerance time.Duration) (bool, string) {
	if callerAt.IsZero() || calleeAt.IsZero() {
		return true, "time_unknown"
	}
	if calleeAt.After(callerAt.Add(tolerance)) {
		return false, "time_causal_order"
	}
	return true, "time_order_ok"
}

func (a *analyzer) applyTemporalFilter(res *Result) {
	for _, ce := range a.subEdges {
		callerNode := a.nodeByID[ce.Caller]
		calleeNode := a.nodeByID[ce.Callee]
		valid, code := temporalVerdict(callerNode.AnomalyAt, calleeNode.AnomalyAt, a.cfg.TimeTolerance)
		ce.TimeCausal = valid
		sameSCC := a.sccOf[ce.Caller] == a.sccOf[ce.Callee]

		if !valid && !sameSCC {
			a.filtered = append(a.filtered, FilteredEdge{
				Caller:          ce.Caller,
				Callee:          ce.Callee,
				ReasonCode:      code,
				Reason:          fmt.Sprintf("下游节点 %q 异常发生于 %s，晚于上游 %q 告警时间 %s；该边不满足因果时间顺序，已从归因图剔除", ce.Callee, calleeNode.AnomalyAt.Format(time.RFC3339), ce.Caller, callerNode.AnomalyAt.Format(time.RFC3339)),
				CallerAnomalyAt: callerNode.AnomalyAt,
				CalleeAnomalyAt: calleeNode.AnomalyAt,
			})
			continue
		}
		a.causal = append(a.causal, ce)
		if _, exists := a.hopEdge[[2]string{ce.Caller, ce.Callee}]; !exists {
			a.hopEdge[[2]string{ce.Caller, ce.Callee}] = ce
		}
	}
}

func (a *analyzer) buildCausalGraph() {
	for _, ce := range a.causal {
		a.causalAdj[ce.Caller] = append(a.causalAdj[ce.Caller], weightedEdge{
			To:     ce.Callee,
			Weight: ce.Weight,
		})
	}
	for u := range a.causalAdj {
		sort.SliceStable(a.causalAdj[u], func(i, j int) bool {
			if a.causalAdj[u][i].To != a.causalAdj[u][j].To {
				return a.causalAdj[u][i].To < a.causalAdj[u][j].To
			}
			return a.causalAdj[u][i].Weight < a.causalAdj[u][j].Weight
		})
	}
}

// randomWalk runs a restarted random walk (row-vector iteration) on adj.
// ids are the indexed states; seed gives the restart distribution weight per
// state. The iteration count cap makes termination guaranteed.
func randomWalk(ids []string, adj map[string][]weightedEdge, seed map[string]float64, restart float64, maxSteps int, eps float64) ([]float64, int, bool) {
	index := make(map[string]int, len(ids))
	for i, id := range ids {
		index[id] = i
	}
	outWeight := make(map[string]float64, len(ids))
	for u, edges := range adj {
		var sum float64
		for _, e := range edges {
			sum += e.Weight
		}
		outWeight[u] = sum
	}

	current := make([]float64, len(ids))
	for i, id := range ids {
		current[i] = seed[id]
	}

	converged := false
	steps := 0
	for step := 1; step <= maxSteps; step++ {
		steps = step
		next := make([]float64, len(ids))
		for i, u := range ids {
			next[i] += restart * seed[u]
			if ow := outWeight[u]; ow > 0 {
				flow := (1 - restart) * current[i]
				for _, e := range adj[u] {
					j, ok := index[e.To]
					if !ok {
						continue
					}
					next[j] += flow * e.Weight / ow
				}
			}
		}
		delta := 0.0
		for i := range current {
			if d := math.Abs(next[i] - current[i]); d > delta {
				delta = d
			}
		}
		current = next
		if delta < eps {
			converged = true
			break
		}
	}
	return current, steps, converged
}

func (a *analyzer) runNodeWalk(res *Result) {
	seed := make(map[string]float64, len(a.anomIDs))
	for _, id := range a.anomIDs {
		seed[id] = a.signals[id].Severity
	}
	scores, steps, converged := randomWalk(a.anomIDs, a.causalAdj, seed,
		a.cfg.RestartProb, a.cfg.MaxWalkSteps, a.cfg.ConvergenceEps)
	for i, id := range a.anomIDs {
		a.walkScore[id] = scores[i]
	}
	res.Stats.WalkIterations = steps
	res.Stats.WalkConverged = converged
	if !converged {
		res.Warnings = append(res.Warnings, fmt.Sprintf("node random walk did not converge within %d steps; scores are bounded by iteration cap", a.cfg.MaxWalkSteps))
	}
}

func (a *analyzer) runSCCWalk() {
	cond := buildCondensation(a.sccOf, len(a.sccs), a.causal)
	labels := make([]string, len(a.sccs))
	seed := make(map[string]float64, len(a.sccs))
	adj := make(map[string][]weightedEdge)
	for _, s := range a.sccs {
		label := sccLabel(s.ID)
		labels[s.ID] = label
		var sum float64
		for _, m := range s.Members {
			sum += a.signals[m].Severity
		}
		seed[label] = sum
	}
	for _, ce := range cond {
		from := sccLabel(ce.From)
		to := sccLabel(ce.To)
		adj[from] = append(adj[from], weightedEdge{To: to, Weight: ce.Weight})
	}
	for u := range adj {
		sort.SliceStable(adj[u], func(i, j int) bool { return adj[u][i].To < adj[u][j].To })
	}
	scores, steps, converged := randomWalk(labels, adj, seed,
		a.cfg.RestartProb, a.cfg.MaxWalkSteps, a.cfg.ConvergenceEps)
	for i, s := range a.sccs {
		a.sccWalk[s.ID] = scores[i]
	}
	// Condensed walk convergence is implied by the same contraction; record
	// iteration count on the result through the analyzer if needed.
	a.condWalkSteps = steps
	a.condWalkConverged = converged
}

func sccLabel(id int) string { return fmt.Sprintf("scc-%d", id) }

func (a *analyzer) computeExplanation() {
	for _, u := range a.anomIDs {
		var numerator, denominator float64
		for _, e := range a.causalAdj[u] {
			// Circular SCC-internal edges cannot explain a node's fault from
			// an independent downstream cause; exclude them from the ratio.
			if a.sccOf[e.To] == a.sccOf[u] {
				continue
			}
			denominator += e.Weight
			numerator += e.Weight * a.signals[e.To].ErrorComponent
		}
		if denominator > 0 {
			a.explain[u] = clamp01(numerator / denominator)
		}
	}
}

func (a *analyzer) findEarliest() {
	for _, id := range a.anomIDs {
		at := a.nodeByID[id].AnomalyAt
		if at.IsZero() {
			continue
		}
		if a.earliest.IsZero() || at.Before(a.earliest) {
			a.earliest = at
		}
	}
}

func (a *analyzer) scoreCandidates() []RootCause {
	wSum := a.cfg.WalkWeight + a.cfg.IntrinsicWeight + a.cfg.ChangeWeight + a.cfg.TimeWeight
	if wSum <= 0 {
		wSum = 1
	}

	maxWalk := 0.0
	for _, id := range a.anomIDs {
		if a.walkScore[id] > maxWalk {
			maxWalk = a.walkScore[id]
		}
	}

	out := make([]RootCause, 0, len(a.anomIDs))
	for _, id := range a.anomIDs {
		n := a.nodeByID[id]
		sig := a.signals[id]

		walkNorm := 0.0
		if maxWalk > 0 {
			walkNorm = a.walkScore[id] / maxWalk
		}
		changeDecay, topChange := changePrior(n, a.now, a.cfg)
		timeScore := timeCausalScore(n.AnomalyAt, a.earliest, a.cfg.TimeScale)

		base := (a.cfg.WalkWeight*walkNorm +
			a.cfg.IntrinsicWeight*sig.Severity +
			a.cfg.ChangeWeight*changeDecay +
			a.cfg.TimeWeight*timeScore) / wSum

		ownIntrinsic := math.Max(sig.LatencyComponent, sig.SaturationComponent)
		purity := a.explain[id] * (1 - ownIntrinsic)
		penalty := 1 - a.cfg.PenaltyStrength*purity
		penalty = clamp01(penalty)

		score := clamp01(base * penalty)
		pure := a.explain[id] >= a.cfg.PureExplainThreshold &&
			ownIntrinsic <= a.cfg.PureIntrinsicThreshold

		rc := RootCause{
			NodeID:          id,
			Score:           score,
			SCCID:           a.sccOf[id],
			InCycle:         a.sccsOfCycle(id),
			PurePropagation: pure,
			Signals:         sig,
			WalkScore:       a.walkScore[id],
			WalkNorm:        walkNorm,
			IntrinsicScore:  sig.Severity,
			ChangeScore:     changeDecay,
			TimeScore:       timeScore,
			ExplainFraction: a.explain[id],
			PenaltyFactor:   penalty,
			TopChange:       topChange,
		}
		out = append(out, rc)
	}
	return out
}

func (a *analyzer) sccFor(id string) *SCC {
	cid, ok := a.sccOf[id]
	if !ok {
		return nil
	}
	for i := range a.sccs {
		if a.sccs[i].ID == cid {
			return &a.sccs[i]
		}
	}
	return nil
}

func (a *analyzer) sccsOfCycle(id string) bool {
	s := a.sccFor(id)
	return s != nil && s.Cyclic
}

func sortCandidates(cs []RootCause) {
	sort.SliceStable(cs, func(i, j int) bool {
		if cs[i].Score != cs[j].Score {
			return cs[i].Score > cs[j].Score
		}
		return cs[i].NodeID < cs[j].NodeID
	})
}

func (a *analyzer) buildSCCInfo(candidates []RootCause, res *Result) {
	bestScore := make(map[int]float64)
	bestID := make(map[int]string)
	for _, rc := range candidates {
		cid := rc.SCCID
		if prev, ok := bestScore[cid]; !ok || rc.Score > prev || (rc.Score == prev && rc.NodeID < bestID[cid]) {
			bestScore[cid] = rc.Score
			bestID[cid] = rc.NodeID
		}
	}
	for _, s := range a.sccs {
		members := append([]string(nil), s.Members...)
		res.SCCs = append(res.SCCs, SCCInfo{
			ID:        s.ID,
			Members:   members,
			Cyclic:    s.Cyclic,
			RootID:    bestID[s.ID],
			WalkScore: a.sccWalk[s.ID],
		})
	}
	res.Stats.CondensedWalkIter = a.condWalkSteps
	res.Stats.CondensedConverged = a.condWalkConverged
}
