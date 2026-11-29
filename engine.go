package rsvpte

import (
	"fmt"
	"math"
	"sort"
	"sync"
)

type linkState struct {
	cfg        Link
	reserved   [8]Bandwidth
	unreserved [8]Bandwidth
	members    map[LSPID]struct{}
}

// LSP is an RSVP-TE label-switched path.
type LSP struct {
	ID              LSPID
	TunnelID        TunnelID
	Source          NodeID
	Destination     NodeID
	Bandwidth       Bandwidth
	SetupPriority   Priority
	HoldingPriority Priority
	AdminGroups     AdminGroupFilter
	MaxHops         int
	Metric          MetricType
	State           LSPState
	Links           []LinkID
	Nodes           []NodeID
	MetricValue     float64
	ExcludeSRLG     SRLGSet
}

// Clone returns a deep copy of the LSP.
func (l LSP) Clone() LSP {
	l.Links = append([]LinkID(nil), l.Links...)
	l.Nodes = append([]NodeID(nil), l.Nodes...)
	l.ExcludeSRLG = l.ExcludeSRLG.Clone()
	return l
}

// Engine is a concurrency-safe RSVP-TE control-plane state machine.
type Engine struct {
	mu      sync.RWMutex
	links   map[LinkID]*linkState
	out     map[NodeID][]LinkID
	nodes   map[NodeID]struct{}
	lsps    map[LSPID]*LSP
	tunnels map[TunnelID]map[LSPID]struct{}
	openMBB map[TunnelID]*MBBTransaction
}

// NewEngine returns an empty engine.
func NewEngine() *Engine {
	return &Engine{
		links:   make(map[LinkID]*linkState),
		out:     make(map[NodeID][]LinkID),
		nodes:   make(map[NodeID]struct{}),
		lsps:    make(map[LSPID]*LSP),
		tunnels: make(map[TunnelID]map[LSPID]struct{}),
		openMBB: make(map[TunnelID]*MBBTransaction),
	}
}

// NewEngineFromTopology copies a topology into a new engine.
func NewEngineFromTopology(t *Topology) (*Engine, error) {
	if t == nil {
		return nil, invalidRequest("nil topology")
	}
	e := NewEngine()
	for _, n := range t.Nodes() {
		e.nodes[n] = struct{}{}
	}
	for _, l := range t.Links() {
		if err := e.addLinkLocked(l); err != nil {
			return nil, err
		}
	}
	return e, nil
}

// AddNode adds an isolated node. Adding an existing node is a no-op.
func (e *Engine) AddNode(id NodeID) error {
	if id == "" {
		return fmt.Errorf("%w: empty node id", ErrInvalidRequest)
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	e.nodes[id] = struct{}{}
	return nil
}

// AddLink validates and adds a directed link.
func (e *Engine) AddLink(l Link) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.addLinkLocked(l)
}

func (e *Engine) addLinkLocked(l Link) error {
	if err := l.validate(); err != nil {
		return err
	}
	if _, ok := e.links[l.ID]; ok {
		return fmt.Errorf("%w: %q", ErrDuplicateLink, l.ID)
	}
	st := &linkState{
		cfg:     l.clone(),
		members: make(map[LSPID]struct{}),
	}
	e.links[l.ID] = st
	e.nodes[l.From] = struct{}{}
	e.nodes[l.To] = struct{}{}
	e.out[l.From] = append(e.out[l.From], l.ID)
	sort.Slice(e.out[l.From], func(i, j int) bool {
		return e.out[l.From][i] < e.out[l.From][j]
	})
	e.rebuildLinkLocked(st)
	return nil
}

// RemoveLink removes a link that is not used by any LSP.
func (e *Engine) RemoveLink(id LinkID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	st, ok := e.links[id]
	if !ok {
		return fmt.Errorf("%w: %q", ErrUnknownLink, id)
	}
	if len(st.members) != 0 {
		return fmt.Errorf("%w: %q", ErrLinkInUse, id)
	}
	delete(e.links, id)
	adj := e.out[st.cfg.From]
	for i, lid := range adj {
		if lid == id {
			adj = append(adj[:i], adj[i+1:]...)
			break
		}
	}
	e.out[st.cfg.From] = adj
	return nil
}

// Link returns a copy of a link's configuration.
func (e *Engine) Link(id LinkID) (Link, bool) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	st, ok := e.links[id]
	if !ok {
		return Link{}, false
	}
	return st.cfg.clone(), true
}

// Links returns a copy of every link configuration, sorted by LinkID.
func (e *Engine) Links() []Link {
	e.mu.RLock()
	defer e.mu.RUnlock()
	out := make([]Link, 0, len(e.links))
	for _, st := range e.links {
		out = append(out, st.cfg.clone())
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ID < out[j].ID })
	return out
}

// Nodes returns the node IDs in ascending order.
func (e *Engine) Nodes() []NodeID {
	e.mu.RLock()
	defer e.mu.RUnlock()
	out := make([]NodeID, 0, len(e.nodes))
	for id := range e.nodes {
		out = append(out, id)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// LSP returns a copy of one LSP.
func (e *Engine) LSP(id LSPID) (LSP, bool) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	lsp, ok := e.lsps[id]
	if !ok {
		return LSP{}, false
	}
	return lsp.Clone(), true
}

// LSPs returns copies of all LSPs in ascending LSPID order.
func (e *Engine) LSPs() []LSP {
	e.mu.RLock()
	defer e.mu.RUnlock()
	out := make([]LSP, 0, len(e.lsps))
	for _, lsp := range e.lsps {
		out = append(out, lsp.Clone())
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ID < out[j].ID })
	return out
}

// TunnelLSPs returns copies of the LSPs belonging to a tunnel, sorted by ID.
func (e *Engine) TunnelLSPs(id TunnelID) []LSP {
	e.mu.RLock()
	defer e.mu.RUnlock()
	ids := e.tunnels[id]
	out := make([]LSP, 0, len(ids))
	for lspID := range ids {
		if lsp := e.lsps[lspID]; lsp != nil {
			out = append(out, lsp.Clone())
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ID < out[j].ID })
	return out
}

// Tunnel returns the LSP IDs of a tunnel, sorted by ID.
func (e *Engine) Tunnel(id TunnelID) ([]LSPID, bool) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	ids, ok := e.tunnels[id]
	if !ok {
		return nil, false
	}
	out := make([]LSPID, 0, len(ids))
	for id := range ids {
		out = append(out, id)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out, true
}

// Teardown removes one LSP and releases its bandwidth on every link it uses.
func (e *Engine) Teardown(id LSPID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	lsp, ok := e.lsps[id]
	if !ok {
		return fmt.Errorf("%w: %q", ErrUnknownLSP, id)
	}
	if e.openMBB[lsp.TunnelID] != nil {
		return fmt.Errorf("%w: %q", ErrMBBInProgress, lsp.TunnelID)
	}
	e.removeLSPLocked(id)
	return nil
}

// TeardownTunnel removes all LSPs of a tunnel and releases their bandwidth.
func (e *Engine) TeardownTunnel(id TunnelID) ([]LSPID, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	ids := e.tunnels[id]
	if len(ids) == 0 {
		return nil, fmt.Errorf("%w: %q", ErrUnknownTunnel, id)
	}
	if e.openMBB[id] != nil {
		return nil, fmt.Errorf("%w: %q", ErrMBBInProgress, id)
	}
	out := make([]LSPID, 0, len(ids))
	for lspID := range ids {
		out = append(out, lspID)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	for _, lspID := range out {
		e.removeLSPLocked(lspID)
	}
	return out, nil
}

func (e *Engine) removeLSPLocked(id LSPID) *LSP {
	lsp := e.lsps[id]
	if lsp == nil {
		return nil
	}
	delete(e.lsps, id)
	if members := e.tunnels[lsp.TunnelID]; members != nil {
		delete(members, id)
		if len(members) == 0 {
			delete(e.tunnels, lsp.TunnelID)
		}
	}
	for _, lid := range lsp.Links {
		if st := e.links[lid]; st != nil {
			delete(st.members, id)
			e.rebuildLinkLocked(st)
		}
	}
	return lsp
}

func (e *Engine) insertLSPLocked(lsp *LSP) {
	e.lsps[lsp.ID] = lsp
	members := e.tunnels[lsp.TunnelID]
	if members == nil {
		members = make(map[LSPID]struct{})
		e.tunnels[lsp.TunnelID] = members
	}
	members[lsp.ID] = struct{}{}
	for _, lid := range lsp.Links {
		st := e.links[lid]
		if st == nil {
			continue
		}
		st.members[lsp.ID] = struct{}{}
		e.rebuildLinkLocked(st)
	}
}

func (e *Engine) rebuildLinkLocked(st *linkState) {
	type share struct {
		bw       Bandwidth
		priority Priority
		set      bool
	}
	shares := make(map[TunnelID]share)
	for id := range st.members {
		lsp := e.lsps[id]
		if lsp == nil {
			continue
		}
		sh := shares[lsp.TunnelID]
		if !sh.set {
			sh.priority = lsp.HoldingPriority
			sh.set = true
		} else if lsp.HoldingPriority < sh.priority {
			// Keep the strongest priority for the shared reservation. This is
			// conservative if a tunnel is misconfigured with mixed priorities.
			sh.priority = lsp.HoldingPriority
		}
		if bandwidthGT(lsp.Bandwidth, sh.bw) {
			sh.bw = lsp.Bandwidth
		}
		shares[lsp.TunnelID] = sh
	}

	var reserved [8]Bandwidth
	for _, sh := range shares {
		if sh.set {
			reserved[sh.priority] += sh.bw
		}
	}
	st.reserved = reserved

	var cumulative Bandwidth
	for p := 0; p < 8; p++ {
		cumulative += reserved[p]
		u := st.cfg.Capacity - cumulative
		if u < 0 && bandwidthEQ(u, 0) {
			u = 0
		}
		st.unreserved[p] = u
	}
}

func (e *Engine) tunnelShareLocked(linkID LinkID, tunnel TunnelID) (Bandwidth, Priority, bool) {
	if tunnel == "" {
		return 0, 0, false
	}
	st := e.links[linkID]
	if st == nil {
		return 0, 0, false
	}
	var maxBW Bandwidth
	var prio Priority
	found := false
	for id := range st.members {
		lsp := e.lsps[id]
		if lsp == nil || lsp.TunnelID != tunnel {
			continue
		}
		if !found || lsp.HoldingPriority < prio {
			prio = lsp.HoldingPriority
		}
		if bandwidthGT(lsp.Bandwidth, maxBW) {
			maxBW = lsp.Bandwidth
		}
		found = true
	}
	return maxBW, prio, found
}

func (e *Engine) tunnelPrioritiesLocked(tunnel TunnelID) (Priority, Priority, bool) {
	var setup, holding Priority
	found := false
	for lspID := range e.tunnels[tunnel] {
		lsp := e.lsps[lspID]
		if lsp == nil {
			continue
		}
		if !found {
			setup, holding = lsp.SetupPriority, lsp.HoldingPriority
			found = true
			continue
		}
		if lsp.SetupPriority < setup {
			setup = lsp.SetupPriority
		}
		if lsp.HoldingPriority < holding {
			holding = lsp.HoldingPriority
		}
	}
	return setup, holding, found
}

// Ledger is an immutable snapshot of one link's reservation ledger.
type Ledger struct {
	LinkID              LinkID
	Capacity            Bandwidth
	Reserved            [8]Bandwidth
	UnreservedBandwidth [8]Bandwidth
	LSPs                []LSPID
	Down                bool
}

// LinkLedger is an alias for Ledger.
type LinkLedger = Ledger

// Ledger returns a snapshot of a link's per-priority reservation ledger.
func (e *Engine) Ledger(id LinkID) (Ledger, bool) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	st, ok := e.links[id]
	if !ok {
		return Ledger{}, false
	}
	out := Ledger{
		LinkID:              id,
		Capacity:            st.cfg.Capacity,
		Reserved:            st.reserved,
		UnreservedBandwidth: st.unreserved,
		Down:                st.cfg.Down,
		LSPs:                make([]LSPID, 0, len(st.members)),
	}
	for lspID := range st.members {
		out.LSPs = append(out.LSPs, lspID)
	}
	sort.Slice(out.LSPs, func(i, j int) bool { return out.LSPs[i] < out.LSPs[j] })
	return out, true
}

// Unreserved returns one link's unreserved bandwidth at priority p.
func (e *Engine) Unreserved(id LinkID, p Priority) (Bandwidth, error) {
	if !p.Valid() {
		return 0, fmt.Errorf("%w: %d", ErrPriority, p)
	}
	e.mu.RLock()
	defer e.mu.RUnlock()
	st, ok := e.links[id]
	if !ok {
		return 0, fmt.Errorf("%w: %q", ErrUnknownLink, id)
	}
	return st.unreserved[p], nil
}

// UnreservedBandwidth is an alias for Unreserved.
func (e *Engine) UnreservedBandwidth(id LinkID, p Priority) (Bandwidth, error) {
	return e.Unreserved(id, p)
}

// Refresh performs soft-state reconciliation: it recomputes every link ledger
// from the LSP database and verifies internal invariants.
func (e *Engine) Refresh() error {
	e.mu.Lock()
	defer e.mu.Unlock()
	for _, st := range e.links {
		e.rebuildLinkLocked(st)
	}
	return e.checkInvariantsLocked()
}

// Validate verifies internal ledger and membership invariants.
func (e *Engine) Validate() error {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return e.checkInvariantsLocked()
}

func (e *Engine) checkInvariantsLocked() error {
	for lid, st := range e.links {
		var expected [8]Bandwidth
		seen := make(map[LSPID]struct{})
		shares := make(map[TunnelID]struct {
			bw   Bandwidth
			prio Priority
		})
		for id := range st.members {
			lsp := e.lsps[id]
			if lsp == nil {
				return fmt.Errorf("%w: link %q references missing LSP %q", ErrInconsistentState, lid, id)
			}
			seen[id] = struct{}{}
			uses := false
			for _, used := range lsp.Links {
				if used == lid {
					uses = true
					break
				}
			}
			if !uses {
				return fmt.Errorf("%w: LSP %q is not on link %q", ErrInconsistentState, id, lid)
			}
			sh, ok := shares[lsp.TunnelID]
			if !ok || lsp.HoldingPriority < sh.prio {
				sh.prio = lsp.HoldingPriority
			}
			if bandwidthGT(lsp.Bandwidth, sh.bw) {
				sh.bw = lsp.Bandwidth
			}
			shares[lsp.TunnelID] = sh
		}
		for _, sh := range shares {
			expected[sh.prio] += sh.bw
		}
		for p := 0; p < 8; p++ {
			if !bandwidthEQ(expected[p], st.reserved[p]) {
				return fmt.Errorf("%w: link %q reserved[%d] mismatch", ErrInconsistentState, lid, p)
			}
		}
		var cumulative Bandwidth
		for p := 0; p < 8; p++ {
			cumulative += expected[p]
			if bandwidthGT(cumulative, st.cfg.Capacity) {
				return fmt.Errorf("%w: link %q is over capacity", ErrInconsistentState, lid)
			}
			want := st.cfg.Capacity - cumulative
			if want < 0 && bandwidthEQ(want, 0) {
				want = 0
			}
			if !bandwidthEQ(st.unreserved[p], want) {
				return fmt.Errorf("%w: link %q unreserved[%d] mismatch", ErrInconsistentState, lid, p)
			}
		}
		if len(seen) != len(st.members) {
			return fmt.Errorf("%w: link %q membership mismatch", ErrInconsistentState, lid)
		}
	}
	for id, lsp := range e.lsps {
		if lsp.ID != id {
			return fmt.Errorf("%w: LSP map key %q contains %q", ErrInconsistentState, id, lsp.ID)
		}
		if !lsp.Bandwidth.Valid() || lsp.Bandwidth <= 0 {
			return fmt.Errorf("%w: LSP %q has invalid bandwidth", ErrInconsistentState, id)
		}
		if !lsp.SetupPriority.Valid() || !lsp.HoldingPriority.Valid() || lsp.SetupPriority < lsp.HoldingPriority {
			return fmt.Errorf("%w: LSP %q has invalid priorities", ErrInconsistentState, id)
		}
		if len(lsp.Links) == 0 {
			return fmt.Errorf("%w: LSP %q has an empty path", ErrInconsistentState, id)
		}
		if len(lsp.Nodes) != len(lsp.Links)+1 || lsp.Nodes[0] != lsp.Source || lsp.Nodes[len(lsp.Nodes)-1] != lsp.Destination {
			return fmt.Errorf("%w: LSP %q has inconsistent node path", ErrInconsistentState, id)
		}
		for _, lid := range lsp.Links {
			st := e.links[lid]
			if st == nil {
				return fmt.Errorf("%w: LSP %q references missing link %q", ErrInconsistentState, id, lid)
			}
			if _, ok := st.members[id]; !ok {
				return fmt.Errorf("%w: LSP %q missing from link %q", ErrInconsistentState, id, lid)
			}
		}
		for i, lid := range lsp.Links {
			st := e.links[lid]
			if st.cfg.From != lsp.Nodes[i] || st.cfg.To != lsp.Nodes[i+1] {
				return fmt.Errorf("%w: LSP %q path is not contiguous", ErrInconsistentState, id)
			}
		}
		members := e.tunnels[lsp.TunnelID]
		if _, ok := members[id]; !ok {
			return fmt.Errorf("%w: LSP %q missing from tunnel %q", ErrInconsistentState, id, lsp.TunnelID)
		}
	}
	return nil
}

func finite(v float64) bool {
	return !math.IsNaN(v) && !math.IsInf(v, 0)
}
