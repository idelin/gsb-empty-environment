package rsvpte

import (
	"container/heap"
	"fmt"
)

// PathRequest describes a CSPF path computation and, when used by Setup or an
// MBB request, the reservation that will be created.
type PathRequest struct {
	Source      NodeID
	Destination NodeID

	Bandwidth       Bandwidth
	SetupPriority   Priority
	HoldingPriority Priority

	AdminGroups AdminGroupFilter
	MaxHops     int
	Metric      MetricType

	// ExcludeSRLG forbids links that belong to any of these SRLGs.
	ExcludeSRLG SRLGSet
	// SRLGDisjointFrom resolves the current paths of these LSPs and forbids
	// links that share an SRLG with any of them.
	SRLGDisjointFrom []LSPID
	// SRLGDisjointTunnels is like SRLGDisjointFrom, but covers every LSP in
	// each tunnel.
	SRLGDisjointTunnels []TunnelID
}

// PathResult is a computed CSPF path.
type PathResult struct {
	Links  []LinkID
	Nodes  []NodeID
	Metric float64
	Hops   int
}

// Clone returns a deep copy of the result.
func (p PathResult) Clone() PathResult {
	p.Links = append([]LinkID(nil), p.Links...)
	p.Nodes = append([]NodeID(nil), p.Nodes...)
	return p
}

// ContainsLink reports whether the path traverses id.
func (p PathResult) ContainsLink(id LinkID) bool {
	for _, link := range p.Links {
		if link == id {
			return true
		}
	}
	return false
}

func validatePathRequest(req PathRequest) error {
	if req.Source == "" || req.Destination == "" {
		return invalidRequest("source and destination are required")
	}
	if req.Source == req.Destination {
		return fmt.Errorf("%w: %q", ErrSameEndpoint, req.Source)
	}
	if !req.Bandwidth.Valid() || req.Bandwidth <= 0 {
		return fmt.Errorf("%w: %s", ErrBandwidth, req.Bandwidth)
	}
	if !req.SetupPriority.Valid() || !req.HoldingPriority.Valid() {
		return fmt.Errorf("%w: setup=%d holding=%d", ErrPriority, req.SetupPriority, req.HoldingPriority)
	}
	if req.SetupPriority < req.HoldingPriority {
		return fmt.Errorf("%w: setup priority %d is stronger than holding priority %d",
			ErrPriority, req.SetupPriority, req.HoldingPriority)
	}
	if req.MaxHops < 0 {
		return invalidRequest("max hops must be non-negative")
	}
	if !req.Metric.Valid() {
		return invalidRequest("unknown metric type %d", req.Metric)
	}
	return nil
}

// ComputePath runs CSPF for a new tunnel. It does not reserve bandwidth.
func (e *Engine) ComputePath(req PathRequest) (PathResult, error) {
	if err := validatePathRequest(req); err != nil {
		return PathResult{}, err
	}
	e.mu.RLock()
	defer e.mu.RUnlock()
	return e.computePathLocked(req, "")
}

// ComputeTunnelPath runs CSPF for a new LSP of an existing tunnel. The
// existing tunnel's reservation is treated as a Shared Explicit reservation:
// on overlapping links only bandwidth above the current tunnel share is
// charged against the unreserved bandwidth.
func (e *Engine) ComputeTunnelPath(tunnel TunnelID, req PathRequest) (PathResult, error) {
	if err := validatePathRequest(req); err != nil {
		return PathResult{}, err
	}
	e.mu.RLock()
	defer e.mu.RUnlock()
	if len(e.tunnels[tunnel]) == 0 {
		return PathResult{}, fmt.Errorf("%w: %q", ErrUnknownTunnel, tunnel)
	}
	return e.computePathLocked(req, tunnel)
}

func (e *Engine) resolveExclusionsLocked(req PathRequest) (SRLGSet, error) {
	excluded := req.ExcludeSRLG.Clone()
	addLSP := func(id LSPID) error {
		lsp := e.lsps[id]
		if lsp == nil {
			return fmt.Errorf("%w: %q", ErrUnknownLSP, id)
		}
		for _, lid := range lsp.Links {
			if st := e.links[lid]; st != nil {
				for _, srlg := range st.cfg.SRLG {
					excluded.Add(srlg)
				}
			}
		}
		return nil
	}
	for _, id := range req.SRLGDisjointFrom {
		if err := addLSP(id); err != nil {
			return nil, err
		}
	}
	for _, tunnel := range req.SRLGDisjointTunnels {
		ids := e.tunnels[tunnel]
		if len(ids) == 0 {
			return nil, fmt.Errorf("%w: %q", ErrUnknownTunnel, tunnel)
		}
		for id := range ids {
			if err := addLSP(id); err != nil {
				return nil, err
			}
		}
	}
	return excluded, nil
}

func (e *Engine) computePathLocked(req PathRequest, tunnel TunnelID) (PathResult, error) {
	if err := e.checkPathEndpointsLocked(req); err != nil {
		return PathResult{}, err
	}
	if tunnel != "" {
		if len(e.tunnels[tunnel]) == 0 {
			return PathResult{}, fmt.Errorf("%w: %q", ErrUnknownTunnel, tunnel)
		}
		if _, holding, ok := e.tunnelPrioritiesLocked(tunnel); ok && holding != req.HoldingPriority {
			return PathResult{}, fmt.Errorf("%w: tunnel %q holding=%d request holding=%d",
				ErrPriorityMismatch, tunnel, holding, req.HoldingPriority)
		}
	}

	excluded, err := e.resolveExclusionsLocked(req)
	if err != nil {
		return PathResult{}, err
	}
	return e.computePathResolvedLocked(req, tunnel, excluded)
}

func (e *Engine) checkPathEndpointsLocked(req PathRequest) error {
	if _, ok := e.nodes[req.Source]; !ok {
		return fmt.Errorf("%w: %q", ErrUnknownNode, req.Source)
	}
	if _, ok := e.nodes[req.Destination]; !ok {
		return fmt.Errorf("%w: %q", ErrUnknownNode, req.Destination)
	}
	return nil
}

func (e *Engine) computePathResolvedLocked(req PathRequest, tunnel TunnelID, excluded SRLGSet) (PathResult, error) {
	if req.MaxHops == 0 {
		return e.computeUnlimitedPathLocked(req, tunnel, excluded)
	}

	maxHops := req.MaxHops
	if maxHops > len(e.nodes)-1 {
		maxHops = len(e.nodes) - 1
	}
	if maxHops < 0 {
		maxHops = 0
	}

	dist := make([]map[NodeID]float64, maxHops+1)
	prevLink := make([]map[NodeID]LinkID, maxHops+1)
	prevNode := make([]map[NodeID]NodeID, maxHops+1)
	for i := range dist {
		dist[i] = make(map[NodeID]float64)
		prevLink[i] = make(map[NodeID]LinkID)
		prevNode[i] = make(map[NodeID]NodeID)
	}
	dist[0][req.Source] = 0

	pq := &cspfHeap{{node: req.Source, hops: 0, dist: 0}}
	heap.Init(pq)
	for pq.Len() > 0 {
		cur := heap.Pop(pq).(cspfItem)
		d, ok := dist[cur.hops][cur.node]
		if !ok || cur.dist > d {
			continue
		}
		if cur.node == req.Destination {
			return e.reconstructPathLocked(req, cur.hops, dist[cur.hops][cur.node], prevLink, prevNode)
		}
		if cur.hops == maxHops {
			continue
		}
		for _, lid := range e.out[cur.node] {
			st := e.links[lid]
			if st == nil || !e.linkAdmitsLocked(st, req, tunnel, excluded) {
				continue
			}
			nextHops := cur.hops + 1
			nd := cur.dist + st.cfg.metric(req.Metric)
			if !finite(nd) {
				continue
			}
			old, seen := dist[nextHops][st.cfg.To]
			if seen && nd >= old {
				continue
			}
			dist[nextHops][st.cfg.To] = nd
			prevLink[nextHops][st.cfg.To] = lid
			prevNode[nextHops][st.cfg.To] = cur.node
			heap.Push(pq, cspfItem{node: st.cfg.To, hops: nextHops, dist: nd})
		}
	}
	return PathResult{}, fmt.Errorf("%w: %q -> %q", ErrNoPath, req.Source, req.Destination)
}

func (e *Engine) computeUnlimitedPathLocked(req PathRequest, tunnel TunnelID, excluded SRLGSet) (PathResult, error) {
	dist := map[NodeID]float64{req.Source: 0}
	hops := map[NodeID]int{req.Source: 0}
	prevLink := make(map[NodeID]LinkID)
	prevNode := make(map[NodeID]NodeID)

	pq := &cspfHeap{{node: req.Source, hops: 0, dist: 0}}
	heap.Init(pq)
	for pq.Len() > 0 {
		cur := heap.Pop(pq).(cspfItem)
		d, ok := dist[cur.node]
		if !ok || cur.dist > d {
			continue
		}
		if cur.node == req.Destination {
			return e.reconstructSimplePathLocked(req, cur.node, d, hops[cur.node], prevLink, prevNode)
		}
		for _, lid := range e.out[cur.node] {
			st := e.links[lid]
			if st == nil || !e.linkAdmitsLocked(st, req, tunnel, excluded) {
				continue
			}
			nd := cur.dist + st.cfg.metric(req.Metric)
			if !finite(nd) {
				continue
			}
			nextHops := cur.hops + 1
			old, seen := dist[st.cfg.To]
			better := !seen || nd < old || (nd == old && nextHops < hops[st.cfg.To])
			if !better {
				continue
			}
			dist[st.cfg.To] = nd
			hops[st.cfg.To] = nextHops
			prevLink[st.cfg.To] = lid
			prevNode[st.cfg.To] = cur.node
			heap.Push(pq, cspfItem{node: st.cfg.To, hops: nextHops, dist: nd})
		}
	}
	return PathResult{}, fmt.Errorf("%w: %q -> %q", ErrNoPath, req.Source, req.Destination)
}

func (e *Engine) linkAdmitsLocked(st *linkState, req PathRequest, tunnel TunnelID, excluded SRLGSet) bool {
	if st.cfg.Down {
		return false
	}
	if !req.AdminGroups.Matches(st.cfg.AdminGroup) {
		return false
	}
	for _, srlg := range st.cfg.SRLG {
		if excluded.Contains(srlg) {
			return false
		}
	}

	s := req.SetupPriority
	if share, sharePrio, ok := e.tunnelShareLocked(st.cfg.ID, tunnel); ok {
		if sharePrio != req.HoldingPriority {
			return false
		}
		delta := req.Bandwidth
		if !bandwidthGT(req.Bandwidth, share) {
			delta = 0
		} else {
			delta = req.Bandwidth - share
		}
		if sharePrio <= s {
			return !bandwidthGT(delta, st.unreserved[s])
		}
		// The existing share sits in a preemptable bucket. It is kept for
		// MBB, so the whole new bandwidth must fit in the advertised
		// unreserved bandwidth; equivalently delta <= U[s] - share.
		return !bandwidthGT(req.Bandwidth, st.unreserved[s])
	}
	return !bandwidthGT(req.Bandwidth, st.unreserved[s])
}

func (e *Engine) reconstructPathLocked(req PathRequest, hops int, metric float64, prevLink []map[NodeID]LinkID, prevNode []map[NodeID]NodeID) (PathResult, error) {
	links := make([]LinkID, 0, hops)
	nodes := make([]NodeID, 0, hops+1)
	nodes = append(nodes, req.Destination)
	cur := req.Destination
	h := hops
	for h > 0 {
		lid, ok := prevLink[h][cur]
		if !ok {
			return PathResult{}, fmt.Errorf("%w: broken predecessor chain", ErrInconsistentState)
		}
		parent, ok := prevNode[h][cur]
		if !ok {
			return PathResult{}, fmt.Errorf("%w: broken predecessor chain", ErrInconsistentState)
		}
		links = append(links, lid)
		nodes = append(nodes, parent)
		cur = parent
		h--
	}
	for i, j := 0, len(links)-1; i < j; i, j = i+1, j-1 {
		links[i], links[j] = links[j], links[i]
	}
	for i, j := 0, len(nodes)-1; i < j; i, j = i+1, j-1 {
		nodes[i], nodes[j] = nodes[j], nodes[i]
	}
	return PathResult{Links: links, Nodes: nodes, Metric: metric, Hops: hops}, nil
}

func (e *Engine) reconstructSimplePathLocked(req PathRequest, dst NodeID, metric float64, hops int, prevLink map[NodeID]LinkID, prevNode map[NodeID]NodeID) (PathResult, error) {
	links := make([]LinkID, 0, hops)
	nodes := make([]NodeID, 0, hops+1)
	nodes = append(nodes, dst)
	cur := dst
	for h := hops; h > 0; h-- {
		lid, ok := prevLink[cur]
		if !ok {
			return PathResult{}, fmt.Errorf("%w: broken predecessor chain", ErrInconsistentState)
		}
		parent, ok := prevNode[cur]
		if !ok {
			return PathResult{}, fmt.Errorf("%w: broken predecessor chain", ErrInconsistentState)
		}
		links = append(links, lid)
		nodes = append(nodes, parent)
		cur = parent
	}
	for i, j := 0, len(links)-1; i < j; i, j = i+1, j-1 {
		links[i], links[j] = links[j], links[i]
	}
	for i, j := 0, len(nodes)-1; i < j; i, j = i+1, j-1 {
		nodes[i], nodes[j] = nodes[j], nodes[i]
	}
	return PathResult{Links: links, Nodes: nodes, Metric: metric, Hops: hops}, nil
}

type cspfItem struct {
	node NodeID
	hops int
	dist float64
}

type cspfHeap []cspfItem

func (h cspfHeap) Len() int { return len(h) }

func (h cspfHeap) Less(i, j int) bool {
	di, dj := h[i].dist, h[j].dist
	if di != dj {
		return di < dj
	}
	if h[i].hops != h[j].hops {
		return h[i].hops < h[j].hops
	}
	return h[i].node < h[j].node
}

func (h cspfHeap) Swap(i, j int) { h[i], h[j] = h[j], h[i] }

func (h *cspfHeap) Push(x any) { *h = append(*h, x.(cspfItem)) }

func (h *cspfHeap) Pop() any {
	old := *h
	n := len(old)
	it := old[n-1]
	*h = old[:n-1]
	return it
}
