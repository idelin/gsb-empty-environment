package rsvpte

import (
	"fmt"
	"sort"
)

// RerouteFailure records one LSP that could not be restored after a link
// failure.
type RerouteFailure struct {
	LSPID LSPID
	Err   error
}

// FailoverResult reports the outcome of a link-down event.
type FailoverResult struct {
	Link       LinkID
	Affected   []LSPID
	Rerouted   []LSPID
	Failed     []RerouteFailure
	Preempted  []LSPID
	MBBAborted []TunnelID
}

// SetLinkDown marks a link down and reroutes every affected LSP. Each affected
// LSP has its full old path released before rerouting. The reroute queue is
// processed from highest priority to lowest (SetupPriority 0 first) so that
// more important tunnels get first choice of the surviving capacity.
func (e *Engine) SetLinkDown(id LinkID) (*FailoverResult, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	st, ok := e.links[id]
	if !ok {
		return nil, fmt.Errorf("%w: %q", ErrUnknownLink, id)
	}
	if st.cfg.Down {
		return &FailoverResult{Link: id}, nil
	}
	st.cfg.Down = true

	result := &FailoverResult{Link: id}
	for _, txn := range e.openMBB {
		touches := txn.path.ContainsLink(id)
		if !touches {
			for _, oldID := range txn.oldIDs {
				old := e.lsps[oldID]
				if old == nil {
					continue
				}
				for _, lid := range old.Links {
					if lid == id {
						touches = true
						break
					}
				}
				if touches {
					break
				}
			}
		}
		if touches {
			e.rollbackMBBLocked(txn)
			result.MBBAborted = append(result.MBBAborted, txn.tunnel)
		}
	}
	sort.Slice(result.MBBAborted, func(i, j int) bool { return result.MBBAborted[i] < result.MBBAborted[j] })

	affected := make([]*LSP, 0)
	for _, lsp := range e.lsps {
		if lsp.State != LSPStateEstablished {
			continue
		}
		for _, lid := range lsp.Links {
			if lid == id {
				affected = append(affected, lsp)
				break
			}
		}
	}
	sort.Slice(affected, func(i, j int) bool {
		if affected[i].SetupPriority != affected[j].SetupPriority {
			return affected[i].SetupPriority < affected[j].SetupPriority
		}
		if affected[i].HoldingPriority != affected[j].HoldingPriority {
			return affected[i].HoldingPriority < affected[j].HoldingPriority
		}
		return affected[i].ID < affected[j].ID
	})

	for _, lsp := range affected {
		result.Affected = append(result.Affected, lsp.ID)
	}
	// Reclaim every affected reservation before building replacement paths.
	for _, lsp := range affected {
		e.removeLSPLocked(lsp.ID)
	}

	for _, old := range affected {
		spec := setupSpec{
			lspID:  old.ID,
			tunnel: old.TunnelID,
			req: PathRequest{
				Source:          old.Source,
				Destination:     old.Destination,
				Bandwidth:       old.Bandwidth,
				SetupPriority:   old.SetupPriority,
				HoldingPriority: old.HoldingPriority,
				AdminGroups:     old.AdminGroups,
				MaxHops:         old.MaxHops,
				Metric:          old.Metric,
				ExcludeSRLG:     old.ExcludeSRLG.Clone(),
			},
			state:               LSPStateEstablished,
			allowExistingTunnel: true,
		}
		plan, err := e.buildSetupPlanLocked(spec)
		if err != nil {
			result.Failed = append(result.Failed, RerouteFailure{LSPID: old.ID, Err: err})
			continue
		}
		e.applySetupPlanLocked(plan)
		result.Rerouted = append(result.Rerouted, old.ID)
		result.Preempted = append(result.Preempted, victimIDs(plan.victims)...)
	}
	sort.Slice(result.Preempted, func(i, j int) bool { return result.Preempted[i] < result.Preempted[j] })
	return result, nil
}

// FailLink is an alias for SetLinkDown.
func (e *Engine) FailLink(id LinkID) (*FailoverResult, error) {
	return e.SetLinkDown(id)
}

// SetLinkUp marks a link up. It does not automatically move LSPs back to the
// restored path; callers can reoptimize those tunnels explicitly.
func (e *Engine) SetLinkUp(id LinkID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	st, ok := e.links[id]
	if !ok {
		return fmt.Errorf("%w: %q", ErrUnknownLink, id)
	}
	st.cfg.Down = false
	return nil
}
