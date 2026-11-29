package rsvpte

import (
	"fmt"
	"sort"
)

const exactPreemptionLimit = 20

// SetupRequest asks the engine to establish a new LSP and reserve bandwidth
// along its path.
type SetupRequest struct {
	ID       LSPID
	TunnelID TunnelID
	PathRequest
}

// SetupResult describes a successful establishment.
type SetupResult struct {
	LSP       LSP
	Path      PathResult
	Preempted []LSPID
}

// Setup computes a path and atomically establishes an LSP. Preemption is
// planned for the whole path before any tunnel is touched: if path computation
// or global victim selection fails, no reservation changes are made.
func (e *Engine) Setup(req SetupRequest) (*SetupResult, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	plan, err := e.buildSetupPlanLocked(setupSpec{
		lspID:  req.ID,
		tunnel: req.TunnelID,
		req:    req.PathRequest,
		state:  LSPStateEstablished,
	})
	if err != nil {
		return nil, err
	}
	e.applySetupPlanLocked(plan)
	return &SetupResult{
		LSP:       plan.lsp.Clone(),
		Path:      plan.path.Clone(),
		Preempted: victimIDs(plan.victims),
	}, nil
}

// Establish is an alias for Setup.
func (e *Engine) Establish(req SetupRequest) (*SetupResult, error) {
	return e.Setup(req)
}

type setupSpec struct {
	lspID               LSPID
	tunnel              TunnelID
	req                 PathRequest
	state               LSPState
	allowExistingTunnel bool
}

type setupPlan struct {
	lsp     *LSP
	path    PathResult
	victims []*LSP
}

func (e *Engine) buildSetupPlanLocked(spec setupSpec) (*setupPlan, error) {
	if spec.lspID == "" {
		return nil, invalidRequest("LSP id is required")
	}
	if spec.tunnel == "" {
		return nil, invalidRequest("tunnel id is required")
	}
	if err := validatePathRequest(spec.req); err != nil {
		return nil, err
	}
	if spec.state != LSPStateEstablished && spec.state != LSPStateSignaled {
		return nil, invalidRequest("invalid LSP state %d", spec.state)
	}
	if _, exists := e.lsps[spec.lspID]; exists {
		return nil, fmt.Errorf("%w: %q", ErrDuplicateLSP, spec.lspID)
	}
	if len(e.tunnels[spec.tunnel]) != 0 {
		if !spec.allowExistingTunnel {
			return nil, fmt.Errorf("%w: %q", ErrTunnelExists, spec.tunnel)
		}
		if e.openMBB[spec.tunnel] != nil {
			return nil, fmt.Errorf("%w: %q", ErrMBBInProgress, spec.tunnel)
		}
		if _, holding, ok := e.tunnelPrioritiesLocked(spec.tunnel); ok && holding != spec.req.HoldingPriority {
			return nil, fmt.Errorf("%w: tunnel %q holding=%d request holding=%d",
				ErrPriorityMismatch, spec.tunnel, holding, spec.req.HoldingPriority)
		}
	}

	excluded, err := e.resolveExclusionsLocked(spec.req)
	if err != nil {
		return nil, err
	}
	if err := e.checkPathEndpointsLocked(spec.req); err != nil {
		return nil, err
	}
	path, err := e.computePathResolvedLocked(spec.req, spec.tunnel, excluded)
	if err != nil {
		return nil, err
	}

	lsp := &LSP{
		ID:              spec.lspID,
		TunnelID:        spec.tunnel,
		Source:          spec.req.Source,
		Destination:     spec.req.Destination,
		Bandwidth:       spec.req.Bandwidth,
		SetupPriority:   spec.req.SetupPriority,
		HoldingPriority: spec.req.HoldingPriority,
		AdminGroups:     spec.req.AdminGroups,
		MaxHops:         spec.req.MaxHops,
		Metric:          spec.req.Metric,
		State:           spec.state,
		Links:           append([]LinkID(nil), path.Links...),
		Nodes:           append([]NodeID(nil), path.Nodes...),
		MetricValue:     path.Metric,
		ExcludeSRLG:     excluded.Clone(),
	}

	shortfall := make(map[LinkID]Bandwidth)
	for _, lid := range path.Links {
		st := e.links[lid]
		if st == nil {
			return nil, fmt.Errorf("%w: path uses missing link %q", ErrInconsistentState, lid)
		}
		delta := spec.req.Bandwidth
		if share, _, ok := e.tunnelShareLocked(lid, spec.tunnel); ok {
			if bandwidthGT(spec.req.Bandwidth, share) {
				delta = spec.req.Bandwidth - share
			} else {
				delta = 0
			}
		}
		var total Bandwidth
		for _, bw := range st.reserved {
			total += bw
		}
		need := total + delta - st.cfg.Capacity
		if bandwidthGT(need, 0) {
			shortfall[lid] = need
		}
	}

	var victims []*LSP
	if len(shortfall) != 0 {
		victims, err = e.selectVictimsLocked(path.Links, shortfall, spec.req.SetupPriority, spec.tunnel)
		if err != nil {
			return nil, err
		}
		if err := e.verifySimulatedSetupLocked(path.Links, spec.req, spec.tunnel, victims); err != nil {
			return nil, err
		}
	}

	return &setupPlan{lsp: lsp, path: path, victims: victims}, nil
}

func (e *Engine) applySetupPlanLocked(plan *setupPlan) {
	for _, victim := range plan.victims {
		e.removeLSPLocked(victim.ID)
	}
	e.insertLSPLocked(plan.lsp)
}

// verifySimulatedSetupLocked re-checks the complete selected victim set against
// every path link. It prevents a floating-point or shared-tunnel accounting
// mistake from committing an over-subscribed path.
func (e *Engine) verifySimulatedSetupLocked(path []LinkID, req PathRequest, tunnel TunnelID, victims []*LSP) error {
	victimTunnels := make(map[TunnelID]map[LSPID]struct{})
	for _, lsp := range victims {
		ids := victimTunnels[lsp.TunnelID]
		if ids == nil {
			ids = make(map[LSPID]struct{})
			victimTunnels[lsp.TunnelID] = ids
		}
		ids[lsp.ID] = struct{}{}
	}
	for _, lid := range path {
		st := e.links[lid]
		if st == nil {
			return fmt.Errorf("%w: path uses missing link %q", ErrInconsistentState, lid)
		}
		delta := req.Bandwidth
		if share, _, ok := e.tunnelShareLocked(lid, tunnel); ok {
			if bandwidthGT(req.Bandwidth, share) {
				delta = req.Bandwidth - share
			} else {
				delta = 0
			}
		}
		var total Bandwidth
		for _, bw := range st.reserved {
			total += bw
		}
		var freed Bandwidth
		for victimTunnel, removedIDs := range victimTunnels {
			share, _, ok := e.tunnelShareLocked(lid, victimTunnel)
			if !ok {
				continue
			}
			var remaining Bandwidth
			for memberID := range st.members {
				if _, removed := removedIDs[memberID]; removed {
					continue
				}
				other := e.lsps[memberID]
				if other != nil && other.TunnelID == victimTunnel && bandwidthGT(other.Bandwidth, remaining) {
					remaining = other.Bandwidth
				}
			}
			if bandwidthGT(share, remaining) {
				freed += share - remaining
			}
		}
		if bandwidthGT(total+delta-freed, st.cfg.Capacity) {
			return fmt.Errorf("%w: link %q remains oversubscribed after preemption", ErrPreemptionFailed, lid)
		}
	}
	return nil
}

type victimGroup struct {
	tunnel  TunnelID
	lsps    []*LSP
	holding Priority
	total   Bandwidth
	free    []Bandwidth
	id      string
}

func (e *Engine) selectVictimsLocked(path []LinkID, shortfall map[LinkID]Bandwidth, setup Priority, requestTunnel TunnelID) ([]*LSP, error) {
	deficient := make([]LinkID, 0, len(shortfall))
	required := make([]Bandwidth, 0, len(shortfall))
	for _, lid := range path {
		if need := shortfall[lid]; bandwidthGT(need, 0) {
			deficient = append(deficient, lid)
			required = append(required, need)
		}
	}
	if len(deficient) == 0 {
		return nil, nil
	}

	groups := e.buildVictimGroupsLocked(deficient, setup, requestTunnel)
	if len(groups) == 0 {
		return nil, fmt.Errorf("%w: no preemptable LSPs", ErrPreemptionFailed)
	}

	var chosen []*victimGroup
	var ok bool
	if len(groups) <= exactPreemptionLimit {
		chosen, ok = exactSelectVictims(groups, deficient, required)
	} else {
		chosen, ok = greedySelectVictims(groups, deficient, required)
	}
	if !ok || !victimGroupsCover(chosen, len(deficient), required) {
		return nil, fmt.Errorf("%w: required bandwidth cannot be released", ErrPreemptionFailed)
	}

	var out []*LSP
	for _, g := range chosen {
		out = append(out, g.lsps...)
	}
	sortVictims(out)
	return out, nil
}

func (e *Engine) buildVictimGroupsLocked(deficient []LinkID, setup Priority, requestTunnel TunnelID) []*victimGroup {
	byTunnel := make(map[TunnelID][]*LSP)
	ids := make([]LSPID, 0, len(e.lsps))
	for id := range e.lsps {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	for _, id := range ids {
		lsp := e.lsps[id]
		if lsp == nil || lsp.State != LSPStateEstablished {
			continue
		}
		if lsp.HoldingPriority <= setup {
			continue
		}
		if lsp.TunnelID == requestTunnel {
			continue
		}
		if e.openMBB[lsp.TunnelID] != nil {
			continue
		}
		byTunnel[lsp.TunnelID] = append(byTunnel[lsp.TunnelID], lsp)
	}

	tunnels := make([]TunnelID, 0, len(byTunnel))
	for tunnel := range byTunnel {
		tunnels = append(tunnels, tunnel)
	}
	sort.Slice(tunnels, func(i, j int) bool { return tunnels[i] < tunnels[j] })

	out := make([]*victimGroup, 0, len(tunnels))
	for _, tunnel := range tunnels {
		lsps := byTunnel[tunnel]
		sort.Slice(lsps, func(i, j int) bool { return lsps[i].ID < lsps[j].ID })
		holding := lsps[0].HoldingPriority
		consistent := true
		var total Bandwidth
		for _, lsp := range lsps {
			if lsp.HoldingPriority != holding {
				consistent = false
				break
			}
			total += lsp.Bandwidth
		}
		if !consistent {
			continue
		}
		free := make([]Bandwidth, len(deficient))
		helpful := false
		groupIDs := make(map[LSPID]struct{}, len(lsps))
		for _, lsp := range lsps {
			groupIDs[lsp.ID] = struct{}{}
		}
		for i, lid := range deficient {
			share, _, ok := e.tunnelShareLocked(lid, tunnel)
			if !ok || !bandwidthGT(share, 0) {
				continue
			}
			var remaining Bandwidth
			st := e.links[lid]
			for memberID := range st.members {
				if _, removed := groupIDs[memberID]; removed {
					continue
				}
				other := e.lsps[memberID]
				if other != nil && other.TunnelID == tunnel && bandwidthGT(other.Bandwidth, remaining) {
					remaining = other.Bandwidth
				}
			}
			if bandwidthGT(share, remaining) {
				free[i] = share - remaining
				helpful = true
			}
		}
		if !helpful {
			continue
		}
		out = append(out, &victimGroup{
			tunnel:  tunnel,
			lsps:    lsps,
			holding: holding,
			total:   total,
			free:    free,
			id:      string(lsps[0].ID),
		})
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].holding != out[j].holding {
			return out[i].holding > out[j].holding
		}
		if !bandwidthEQ(out[i].total, out[j].total) {
			return bandwidthLT(out[i].total, out[j].total)
		}
		return out[i].id < out[j].id
	})
	return out
}

// preemptionScore is the lexicographic objective for victim selection:
// protect stronger holding priorities first (0 is strongest), then minimize
// total preempted bandwidth, then minimize the number of preempted LSPs.
type preemptionScore struct {
	byPriority [8]Bandwidth
	total      Bandwidth
	count      int
	ids        []LSPID
}

func (s preemptionScore) betterThan(other preemptionScore) bool {
	for h := 0; h < 7; h++ {
		if bandwidthLT(s.byPriority[h], other.byPriority[h]) {
			return true
		}
		if bandwidthGT(s.byPriority[h], other.byPriority[h]) {
			return false
		}
	}
	if bandwidthLT(s.total, other.total) {
		return true
	}
	if bandwidthGT(s.total, other.total) {
		return false
	}
	if s.count != other.count {
		return s.count < other.count
	}
	return compareLSPIDs(s.ids, other.ids) < 0
}

func compareLSPIDs(a, b []LSPID) int {
	for i := 0; i < len(a) && i < len(b); i++ {
		if a[i] < b[i] {
			return -1
		}
		if a[i] > b[i] {
			return 1
		}
	}
	switch {
	case len(a) < len(b):
		return -1
	case len(a) > len(b):
		return 1
	default:
		return 0
	}
}

func exactSelectVictims(groups []*victimGroup, deficient []LinkID, required []Bandwidth) ([]*victimGroup, bool) {
	n := len(groups)
	d := len(deficient)
	suffix := make([][]Bandwidth, n+1)
	suffix[n] = make([]Bandwidth, d)
	for i := n - 1; i >= 0; i-- {
		suffix[i] = make([]Bandwidth, d)
		for j := 0; j < d; j++ {
			suffix[i][j] = suffix[i+1][j] + groups[i].free[j]
		}
	}

	covered := func(cur []Bandwidth) bool {
		for j := 0; j < d; j++ {
			if bandwidthLT(cur[j], required[j]) {
				return false
			}
		}
		return true
	}

	cur := make([]Bandwidth, d)
	selected := make([]int, 0, n)
	var best []*victimGroup
	var bestScore preemptionScore
	haveBest := false

	var score preemptionScore

	var dfs func(int)
	dfs = func(i int) {
		if covered(cur) {
			score.ids = selectedVictimIDs(selected, groups)
			if !haveBest || score.betterThan(bestScore) {
				haveBest = true
				bestScore = score
				bestScore.ids = append([]LSPID(nil), score.ids...)
				best = make([]*victimGroup, len(selected))
				for k, idx := range selected {
					best[k] = groups[idx]
				}
			}
			return
		}
		if i == n {
			return
		}
		for j := 0; j < d; j++ {
			if bandwidthLT(cur[j]+suffix[i][j], required[j]) {
				return
			}
		}
		if haveBest {
			for h := 0; h < 7; h++ {
				if bandwidthGT(score.byPriority[h], bestScore.byPriority[h]) {
					return
				}
			}
			if bandwidthGT(score.total, bestScore.total) {
				return
			}
			if bandwidthEQ(score.total, bestScore.total) && score.count >= bestScore.count {
				return
			}
		}

		helps := false
		for j := 0; j < d; j++ {
			if bandwidthLT(cur[j], required[j]) && bandwidthGT(groups[i].free[j], 0) {
				helps = true
				break
			}
		}
		if helps {
			for j := 0; j < d; j++ {
				cur[j] += groups[i].free[j]
			}
			score.byPriority[groups[i].holding] += groups[i].total
			score.total += groups[i].total
			score.count += len(groups[i].lsps)
			selected = append(selected, i)
			dfs(i + 1)
			selected = selected[:len(selected)-1]
			score.count -= len(groups[i].lsps)
			score.total -= groups[i].total
			score.byPriority[groups[i].holding] -= groups[i].total
			for j := 0; j < d; j++ {
				cur[j] -= groups[i].free[j]
			}
		}
		dfs(i + 1)
	}
	dfs(0)
	return best, haveBest
}

func greedySelectVictims(groups []*victimGroup, deficient []LinkID, required []Bandwidth) ([]*victimGroup, bool) {
	d := len(deficient)
	residual := append([]Bandwidth(nil), required...)
	used := make([]bool, len(groups))
	out := make([]*victimGroup, 0)

	allCovered := func() bool {
		for j := 0; j < d; j++ {
			if bandwidthGT(residual[j], 0) {
				return false
			}
		}
		return true
	}

	for h := 7; h >= 0; h-- {
		for {
			if allCovered() {
				return out, true
			}
			best := -1
			var bestRelief, bestTotal Bandwidth
			bestID := LSPID("")
			for i, g := range groups {
				if used[i] || g.holding != Priority(h) {
					continue
				}
				var relief Bandwidth
				for j := 0; j < d; j++ {
					if residual[j] <= 0 || g.free[j] <= 0 {
						continue
					}
					if bandwidthGT(g.free[j], residual[j]) {
						relief += residual[j]
					} else {
						relief += g.free[j]
					}
				}
				if !bandwidthGT(relief, 0) {
					continue
				}
				if best == -1 || bandwidthGT(relief, bestRelief) ||
					(bandwidthEQ(relief, bestRelief) && bandwidthLT(g.total, bestTotal)) ||
					(bandwidthEQ(relief, bestRelief) && bandwidthEQ(g.total, bestTotal) && LSPID(g.id) < bestID) {
					best = i
					bestRelief = relief
					bestTotal = g.total
					bestID = LSPID(g.id)
				}
			}
			if best == -1 {
				break
			}
			used[best] = true
			out = append(out, groups[best])
			for j := 0; j < d; j++ {
				if residual[j] <= 0 {
					continue
				}
				if !bandwidthGT(groups[best].free[j], residual[j]) {
					residual[j] -= groups[best].free[j]
				} else {
					residual[j] = 0
				}
				if residual[j] < 0 {
					residual[j] = 0
				}
			}
		}
	}
	return out, allCovered()
}

func victimGroupsCover(groups []*victimGroup, d int, required []Bandwidth) bool {
	got := make([]Bandwidth, d)
	for _, g := range groups {
		for j := 0; j < d; j++ {
			got[j] += g.free[j]
		}
	}
	for j := 0; j < d; j++ {
		if bandwidthLT(got[j], required[j]) {
			return false
		}
	}
	return true
}

func selectedVictimIDs(selected []int, groups []*victimGroup) []LSPID {
	ids := make([]LSPID, 0)
	for _, idx := range selected {
		for _, lsp := range groups[idx].lsps {
			ids = append(ids, lsp.ID)
		}
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	return ids
}

func sortVictims(victims []*LSP) {
	sort.Slice(victims, func(i, j int) bool {
		if victims[i].HoldingPriority != victims[j].HoldingPriority {
			return victims[i].HoldingPriority > victims[j].HoldingPriority
		}
		return victims[i].ID < victims[j].ID
	})
}

func victimIDs(victims []*LSP) []LSPID {
	out := make([]LSPID, 0, len(victims))
	for _, lsp := range victims {
		out = append(out, lsp.ID)
	}
	return out
}
