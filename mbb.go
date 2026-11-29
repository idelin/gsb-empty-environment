package rsvpte

import (
	"fmt"
	"sort"
)

// MBBRequest asks for a make-before-break path for an existing tunnel. The new
// LSP must have the same holding priority as the tunnel; the setup priority may
// be equal or stronger.
type MBBRequest struct {
	NewLSPID LSPID
	TunnelID TunnelID
	PathRequest
}

// MBBPlan is an immutable description of a prepared make-before-break
// transaction.
type MBBPlan struct {
	TunnelID     TunnelID
	NewLSPID     LSPID
	OldLSPIDs    []LSPID
	Path         PathResult
	OverlapLinks []LinkID
	Preempted    []LSPID
}

// MBBResult describes a committed make-before-break operation.
type MBBResult struct {
	LSP          LSP
	Path         PathResult
	OldLSPIDs    []LSPID
	Preempted    []LSPID
	OverlapLinks []LinkID
	OldOnlyLinks []LinkID
}

// MBBTransaction is the two-phase state of a make-before-break operation.
// While it is open, both the old and the new LSP reserve bandwidth, and shared
// links are charged max(old, new) rather than old + new.
type MBBTransaction struct {
	e         *Engine
	tunnel    TunnelID
	oldIDs    []LSPID
	newID     LSPID
	path      PathResult
	overlap   []LinkID
	preempted []*LSP
	done      bool
}

// BeginMBB computes and reserves a new path while retaining the old path.
// The new LSP is in LSPStateSignaled until Commit.
func (e *Engine) BeginMBB(req MBBRequest) (*MBBTransaction, error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	if req.TunnelID == "" {
		return nil, invalidRequest("tunnel id is required")
	}
	if req.NewLSPID == "" {
		return nil, invalidRequest("new LSP id is required")
	}
	ids := e.tunnels[req.TunnelID]
	if len(ids) == 0 {
		return nil, fmt.Errorf("%w: %q", ErrUnknownTunnel, req.TunnelID)
	}
	if e.openMBB[req.TunnelID] != nil {
		return nil, fmt.Errorf("%w: %q", ErrMBBInProgress, req.TunnelID)
	}

	oldIDs := make([]LSPID, 0, len(ids))
	oldLinkSet := make(map[LinkID]struct{})
	for id := range ids {
		lsp := e.lsps[id]
		if lsp == nil {
			continue
		}
		oldIDs = append(oldIDs, id)
		for _, lid := range lsp.Links {
			oldLinkSet[lid] = struct{}{}
		}
	}
	sort.Slice(oldIDs, func(i, j int) bool { return oldIDs[i] < oldIDs[j] })
	if len(oldIDs) == 0 {
		return nil, fmt.Errorf("%w: %q", ErrUnknownTunnel, req.TunnelID)
	}

	plan, err := e.buildSetupPlanLocked(setupSpec{
		lspID:               req.NewLSPID,
		tunnel:              req.TunnelID,
		req:                 req.PathRequest,
		state:               LSPStateSignaled,
		allowExistingTunnel: true,
	})
	if err != nil {
		return nil, err
	}
	e.applySetupPlanLocked(plan)

	overlap := make([]LinkID, 0)
	for _, lid := range plan.path.Links {
		if _, ok := oldLinkSet[lid]; ok {
			overlap = append(overlap, lid)
		}
	}
	txn := &MBBTransaction{
		e:         e,
		tunnel:    req.TunnelID,
		oldIDs:    append([]LSPID(nil), oldIDs...),
		newID:     req.NewLSPID,
		path:      plan.path.Clone(),
		overlap:   append([]LinkID(nil), overlap...),
		preempted: append([]*LSP(nil), plan.victims...),
	}
	e.openMBB[req.TunnelID] = txn
	return txn, nil
}

// Plan returns a copy of the prepared transaction description.
func (t *MBBTransaction) Plan() MBBPlan {
	t.e.mu.RLock()
	defer t.e.mu.RUnlock()
	return MBBPlan{
		TunnelID:     t.tunnel,
		NewLSPID:     t.newID,
		OldLSPIDs:    append([]LSPID(nil), t.oldIDs...),
		Path:         t.path.Clone(),
		OverlapLinks: append([]LinkID(nil), t.overlap...),
		Preempted:    victimIDs(t.preempted),
	}
}

// NewLSP returns a copy of the signaled replacement LSP.
func (t *MBBTransaction) NewLSP() (LSP, bool) {
	t.e.mu.RLock()
	defer t.e.mu.RUnlock()
	lsp := t.e.lsps[t.newID]
	if lsp == nil {
		return LSP{}, false
	}
	return lsp.Clone(), true
}

// Done reports whether the transaction has been committed or rolled back.
func (t *MBBTransaction) Done() bool {
	t.e.mu.RLock()
	defer t.e.mu.RUnlock()
	return t.done
}

// Commit activates the new path and removes the old path. Old-only links are
// released during this step; overlap links retain max(old, new) only until the
// old LSP is removed.
func (t *MBBTransaction) Commit() (*MBBResult, error) {
	t.e.mu.Lock()
	defer t.e.mu.Unlock()
	if t.done {
		return nil, fmt.Errorf("%w: %q", ErrMBBFinished, t.tunnel)
	}
	if t.e.openMBB[t.tunnel] != t {
		return nil, fmt.Errorf("%w: %q", ErrMBBFinished, t.tunnel)
	}
	newLSP := t.e.lsps[t.newID]
	if newLSP == nil {
		return nil, fmt.Errorf("%w: replacement LSP %q is missing", ErrInconsistentState, t.newID)
	}
	for _, lid := range t.path.Links {
		st := t.e.links[lid]
		if st == nil || st.cfg.Down {
			return nil, fmt.Errorf("%w: replacement path uses unavailable link %q", ErrNoPath, lid)
		}
	}

	oldOnlySet := make(map[LinkID]struct{})
	for _, id := range t.oldIDs {
		old := t.e.lsps[id]
		if old == nil {
			continue
		}
		for _, lid := range old.Links {
			if !t.path.ContainsLink(lid) {
				oldOnlySet[lid] = struct{}{}
			}
		}
	}

	removedOld := make([]LSPID, 0, len(t.oldIDs))
	for _, id := range t.oldIDs {
		if t.e.lsps[id] == nil {
			continue
		}
		t.e.removeLSPLocked(id)
		removedOld = append(removedOld, id)
	}
	newLSP.State = LSPStateEstablished
	delete(t.e.openMBB, t.tunnel)
	t.done = true

	oldOnly := make([]LinkID, 0, len(oldOnlySet))
	for lid := range oldOnlySet {
		oldOnly = append(oldOnly, lid)
	}
	sort.Slice(oldOnly, func(i, j int) bool { return oldOnly[i] < oldOnly[j] })

	return &MBBResult{
		LSP:          newLSP.Clone(),
		Path:         t.path.Clone(),
		OldLSPIDs:    append([]LSPID(nil), removedOld...),
		Preempted:    victimIDs(t.preempted),
		OverlapLinks: append([]LinkID(nil), t.overlap...),
		OldOnlyLinks: oldOnly,
	}, nil
}

// Rollback removes the replacement path, restores any LSPs preempted during
// BeginMBB, and leaves the old path untouched.
func (t *MBBTransaction) Rollback() error {
	t.e.mu.Lock()
	defer t.e.mu.Unlock()
	if t.done {
		return fmt.Errorf("%w: %q", ErrMBBFinished, t.tunnel)
	}
	if t.e.openMBB[t.tunnel] != t {
		return fmt.Errorf("%w: %q", ErrMBBFinished, t.tunnel)
	}
	t.e.rollbackMBBLocked(t)
	return nil
}

func (e *Engine) rollbackMBBLocked(t *MBBTransaction) {
	if e.lsps[t.newID] != nil {
		e.removeLSPLocked(t.newID)
	}
	for _, lsp := range t.preempted {
		if e.lsps[lsp.ID] == nil {
			e.insertLSPLocked(lsp)
		}
	}
	delete(e.openMBB, t.tunnel)
	t.done = true
}

// Abort is an alias for Rollback.
func (t *MBBTransaction) Abort() error {
	return t.Rollback()
}

// Reoptimize runs BeginMBB followed by Commit. If Commit fails, the
// transaction is rolled back.
func (e *Engine) Reoptimize(req MBBRequest) (*MBBResult, error) {
	txn, err := e.BeginMBB(req)
	if err != nil {
		return nil, err
	}
	result, err := txn.Commit()
	if err != nil {
		_ = txn.Rollback()
		return nil, err
	}
	return result, nil
}

// MakeBeforeBreak is an alias for Reoptimize.
func (e *Engine) MakeBeforeBreak(req MBBRequest) (*MBBResult, error) {
	return e.Reoptimize(req)
}
