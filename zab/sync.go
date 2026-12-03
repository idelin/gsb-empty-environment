package zab

import (
	"fmt"
	"sort"
)

// PeerState is the prospective leader's view of one follower during
// Synchronization. Entries should be the follower's complete ordered log for
// exact payload reconciliation; when only LastZXID is available, the classic
// min/maxCommittedLog classification is used.
type PeerState struct {
	ID               string
	LastZXID         ZXID
	CommittedThrough ZXID
	Entries          []Entry
}

// PeerStateFromLog snapshots a replica log into a PeerState.
func PeerStateFromLog(id string, log *Log) PeerState {
	if log == nil {
		return PeerState{ID: id}
	}
	last, _ := log.Last()
	return PeerState{
		ID:               id,
		LastZXID:         last.ZXID,
		CommittedThrough: log.CommittedThrough(),
		Entries:          log.Entries(),
	}
}

// LeaderHistory is the authoritative history used by the new leader to decide
// synchronization. Committed is the ordered committed log window. Pending is
// retained for boundary visibility and is not force-synced as committed.
type LeaderHistory struct {
	Bounds    LogBounds
	Committed []Entry
	Pending   []Entry
	Snapshot  *Snapshot
}

// NewLeaderHistory validates committed entries and derives their bounds and
// default snapshot.
func NewLeaderHistory(committed []Entry, pending ...Entry) (*LeaderHistory, error) {
	history := &LeaderHistory{
		Committed: cloneEntries(committed),
		Pending:   cloneEntries(pending),
	}
	if err := validateOrderedEntries(history.Committed); err != nil {
		return nil, fmt.Errorf("leader committed history: %w", err)
	}
	if err := validateOrderedEntries(history.Pending); err != nil {
		return nil, fmt.Errorf("leader pending history: %w", err)
	}

	if len(history.Committed) > 0 {
		first := history.Committed[0]
		last := history.Committed[len(history.Committed)-1]
		history.Bounds.MinCommittedLog = first.ZXID
		history.Bounds.MaxCommittedLog = last.ZXID
		history.Bounds.MinProposedLog = first.ZXID
		history.Bounds.MaxProposedLog = last.ZXID
		history.Bounds.LastZXID = last.ZXID
	}
	if len(history.Pending) > 0 {
		if len(history.Committed) > 0 && CompareZXID(history.Pending[0].ZXID, history.Bounds.MaxCommittedLog) <= 0 {
			return nil, fmt.Errorf("%w: pending entries must follow maxCommittedLog", ErrInvalidArgument)
		}
		history.Bounds.MaxProposedLog = history.Pending[len(history.Pending)-1].ZXID
		history.Bounds.LastZXID = history.Bounds.MaxProposedLog
		if history.Bounds.MinProposedLog == InvalidZXID {
			history.Bounds.MinProposedLog = history.Pending[0].ZXID
		}
	}
	history.Snapshot = NewSnapshot(history.Bounds.MaxCommittedLog, history.Committed)
	return history, nil
}

// NewLogLeaderHistory builds the synchronization history from a live leader log.
func NewLogLeaderHistory(log *Log) (*LeaderHistory, error) {
	if log == nil {
		return nil, fmt.Errorf("%w: nil leader log", ErrInvalidArgument)
	}
	committed := log.CommittedEntries()
	committedThrough := log.CommittedThrough()
	var pending []Entry
	for _, entry := range log.Entries() {
		if CompareZXID(entry.ZXID, committedThrough) > 0 {
			pending = append(pending, entry)
		}
	}
	return NewLeaderHistory(committed, pending...)
}

func (h *LeaderHistory) committedEntry(z ZXID) (Entry, bool) {
	for _, entry := range h.Committed {
		if entry.ZXID == z {
			return entry, true
		}
		if CompareZXID(entry.ZXID, z) > 0 {
			break
		}
	}
	return Entry{}, false
}

func (h *LeaderHistory) authoritativeEntry(z ZXID) (Entry, bool) {
	if entry, ok := h.committedEntry(z); ok {
		return entry, true
	}
	if h.Snapshot != nil {
		for _, entry := range h.Snapshot.Entries {
			if entry.ZXID == z {
				return entry, true
			}
			if CompareZXID(entry.ZXID, z) > 0 {
				break
			}
		}
	}
	return Entry{}, false
}

func (h *LeaderHistory) committedAfter(z ZXID) []Entry {
	var result []Entry
	for _, entry := range h.Committed {
		if CompareZXID(entry.ZXID, z) > 0 {
			result = append(result, entry.Clone())
		}
	}
	return result
}

// SyncInstruction is one ordered synchronization command. A DIFF instruction
// carries the exact missing committed entries; TRUNC carries the inclusive
// retained boundary; SNAP carries the complete recovery image.
type SyncInstruction struct {
	Op       MessageType
	Boundary ZXID
	Entries  []Entry
	Snapshot *Snapshot
	Reason   string
}

// Clone returns a deep copy.
func (i SyncInstruction) Clone() SyncInstruction {
	return SyncInstruction{
		Op:       i.Op,
		Boundary: i.Boundary,
		Entries:  cloneEntries(i.Entries),
		Snapshot: i.Snapshot.Clone(),
		Reason:   i.Reason,
	}
}

// SyncPlan is the precise ordered instruction sequence for one follower.
type SyncPlan struct {
	PeerID         string
	NewEpoch       ZXID
	Instructions   []SyncInstruction
	CommonThrough  ZXID
	TargetLastZXID ZXID
	UpToDate       bool
}

// Operations returns the protocol operation sequence, e.g. [TRUNC DIFF].
func (p *SyncPlan) Operations() []MessageType {
	if p == nil {
		return nil
	}
	operations := make([]MessageType, 0, len(p.Instructions))
	for _, instruction := range p.Instructions {
		operations = append(operations, instruction.Op)
	}
	return operations
}

// Apply executes the plan against a follower log while preserving the log's
// own committed-prefix guard.
func (p *SyncPlan) Apply(log *Log) error {
	if p == nil {
		return fmt.Errorf("%w: nil sync plan", ErrInvalidArgument)
	}
	if log == nil {
		return fmt.Errorf("%w: nil follower log", ErrInvalidArgument)
	}
	for index, instruction := range p.Instructions {
		switch instruction.Op {
		case TRUNC:
			if _, err := log.Truncate(instruction.Boundary); err != nil {
				return fmt.Errorf("apply %s instruction %d for peer %q: %w", TRUNC, index, p.PeerID, err)
			}
		case DIFF:
			if err := log.ApplyCommitted(instruction.Entries); err != nil {
				return fmt.Errorf("apply %s instruction %d for peer %q: %w", DIFF, index, p.PeerID, err)
			}
		case SNAP:
			if err := log.ReplaceSnapshot(instruction.Snapshot); err != nil {
				return fmt.Errorf("apply %s instruction %d for peer %q: %w", SNAP, index, p.PeerID, err)
			}
		default:
			return fmt.Errorf("apply sync plan for peer %q: unknown operation %q", p.PeerID, instruction.Op)
		}
	}
	return nil
}

// SyncPlanner adjudicates synchronization for every follower. It is pure with
// respect to the leader history and does not mutate peer logs.
type SyncPlanner struct {
	history  *LeaderHistory
	newEpoch ZXID
}

// NewSyncPlanner creates a planner for an authoritative leader history.
func NewSyncPlanner(history *LeaderHistory) *SyncPlanner {
	return &SyncPlanner{history: history}
}

// NewLogSyncPlanner creates a planner directly from a live leader log.
func NewLogSyncPlanner(log *Log) (*SyncPlanner, error) {
	history, err := NewLogLeaderHistory(log)
	if err != nil {
		return nil, err
	}
	return NewSyncPlanner(history), nil
}

// WithNewEpoch attaches the Discovery result epoch boundary to generated plans.
func (p *SyncPlanner) WithNewEpoch(newEpoch ZXID) *SyncPlanner {
	p.newEpoch = newEpoch
	return p
}

// History returns the planner's authoritative history.
func (p *SyncPlanner) History() *LeaderHistory { return p.history }

// Plan produces the exact DIFF/TRUNC/SNAP sequence for one follower.
func (p *SyncPlanner) Plan(peer PeerState) (*SyncPlan, error) {
	if p == nil || p.history == nil {
		return nil, fmt.Errorf("%w: sync planner has no leader history", ErrInvalidArgument)
	}
	if peer.ID == "" {
		return nil, fmt.Errorf("%w: peer state requires NodeID", ErrInvalidArgument)
	}

	entries := cloneEntries(peer.Entries)
	last := peer.LastZXID
	if len(entries) > 0 {
		if err := validateOrderedEntries(entries); err != nil {
			return nil, fmt.Errorf("peer %q log: %w", peer.ID, err)
		}
		if last == InvalidZXID {
			last = entries[len(entries)-1].ZXID
		} else if CompareZXID(last, entries[len(entries)-1].ZXID) != 0 {
			return nil, fmt.Errorf("%w: peer %q LastZXID %s does not match log tail %s", ErrInvalidArgument, peer.ID, last, entries[len(entries)-1].ZXID)
		}
	}
	if peer.CommittedThrough != InvalidZXID && last != InvalidZXID && CompareZXID(peer.CommittedThrough, last) > 0 {
		return nil, fmt.Errorf("%w: peer %q committedThrough %s is after LastZXID %s", ErrInvalidArgument, peer.ID, peer.CommittedThrough, last)
	}

	if err := p.guardCommittedInvariant(peer, entries); err != nil {
		return nil, err
	}

	bounds := p.history.Bounds
	maxCommitted := bounds.MaxCommittedLog
	minCommitted := bounds.MinCommittedLog
	if maxCommitted == InvalidZXID {
		return nil, fmt.Errorf("%w: cannot synchronize peer %q", ErrNoCommittedLog, peer.ID)
	}
	if peer.CommittedThrough != InvalidZXID && CompareZXID(peer.CommittedThrough, maxCommitted) > 0 {
		return nil, &CommittedDivergenceError{
			PeerID: peer.ID,
			ZXID:   peer.CommittedThrough,
			Reason: "follower committed boundary is above leader maxCommittedLog",
		}
	}

	if minCommitted != InvalidZXID && CompareZXID(last, minCommitted) < 0 {
		return p.snapshotPlan(peer, fmt.Sprintf("peer LastZXID %s is below minCommittedLog %s", last, minCommitted))
	}

	if len(entries) == 0 {
		return p.planByLastZXID(peer, last, maxCommitted)
	}
	return p.planByExactLog(peer, entries, last, maxCommitted)
}

// PlanAll plans a set of followers and stops at the first safety violation.
func (p *SyncPlanner) PlanAll(peers ...PeerState) ([]*SyncPlan, error) {
	plans := make([]*SyncPlan, 0, len(peers))
	for _, peer := range peers {
		plan, err := p.Plan(peer)
		if err != nil {
			return nil, err
		}
		plans = append(plans, plan)
	}
	return plans, nil
}

func (p *SyncPlanner) guardCommittedInvariant(peer PeerState, entries []Entry) error {
	if peer.CommittedThrough == InvalidZXID {
		return nil
	}
	for _, entry := range entries {
		if CompareZXID(entry.ZXID, peer.CommittedThrough) > 0 {
			break
		}
		leaderEntry, ok := p.history.authoritativeEntry(entry.ZXID)
		if !ok {
			return &CommittedDivergenceError{
				PeerID: peer.ID,
				ZXID:   entry.ZXID,
				Reason: "follower committed zxid is absent from leader committed log",
			}
		}
		if !entry.Equal(leaderEntry) {
			return &CommittedDivergenceError{
				PeerID: peer.ID,
				ZXID:   entry.ZXID,
				Reason: "same committed zxid has different payload",
			}
		}
	}
	return nil
}

func (p *SyncPlanner) planByLastZXID(peer PeerState, last, maxCommitted ZXID) (*SyncPlan, error) {
	plan := &SyncPlan{PeerID: peer.ID, NewEpoch: p.newEpoch, TargetLastZXID: maxCommitted}

	switch CompareZXID(last, maxCommitted) {
	case 1:
		plan.Instructions = []SyncInstruction{{
			Op:       TRUNC,
			Boundary: maxCommitted,
			Reason:   fmt.Sprintf("peer LastZXID %s is above maxCommittedLog %s", last, maxCommitted),
		}}
	case 0:
		plan.UpToDate = true
	default:
		missing := p.history.committedAfter(last)
		if len(missing) == 0 {
			plan.UpToDate = true
			return plan, nil
		}
		plan.Instructions = []SyncInstruction{{
			Op:       DIFF,
			Boundary: maxCommitted,
			Entries:  missing,
			Reason:   fmt.Sprintf("peer LastZXID %s is behind maxCommittedLog %s", last, maxCommitted),
		}}
	}
	return plan, nil
}

func (p *SyncPlanner) planByExactLog(peer PeerState, entries []Entry, last, maxCommitted ZXID) (*SyncPlan, error) {
	commonThrough, divergenceAt := reconcileCommittedPrefix(p.history.Committed, entries)
	plan := &SyncPlan{
		PeerID:         peer.ID,
		NewEpoch:       p.newEpoch,
		CommonThrough:  commonThrough,
		TargetLastZXID: maxCommitted,
	}

	if divergenceAt != InvalidZXID {
		if commonThrough == InvalidZXID {
			return p.snapshotPlan(peer, fmt.Sprintf("logs have no common committed prefix; first divergence at %s", divergenceAt))
		}
		plan.Instructions = append(plan.Instructions, SyncInstruction{
			Op:       TRUNC,
			Boundary: commonThrough,
			Reason:   fmt.Sprintf("remove divergent suffix beginning at %s after common point %s", divergenceAt, commonThrough),
		})
	}

	missing := p.history.committedAfter(commonThrough)
	if len(missing) > 0 {
		plan.Instructions = append(plan.Instructions, SyncInstruction{
			Op:       DIFF,
			Boundary: maxCommitted,
			Entries:  missing,
			Reason:   fmt.Sprintf("replay %d committed entries after common point %s", len(missing), commonThrough),
		})
	}

	if len(plan.Instructions) == 0 {
		plan.UpToDate = true
	}
	_ = last
	return plan, nil
}

func (p *SyncPlanner) snapshotPlan(peer PeerState, reason string) (*SyncPlan, error) {
	snapshot := p.history.Snapshot
	if snapshot == nil {
		snapshot = NewSnapshot(p.history.Bounds.MaxCommittedLog, p.history.Committed)
	}
	snapshot = snapshot.Clone()
	target := snapshot.LastZXID
	if target == InvalidZXID {
		target = p.history.Bounds.MaxCommittedLog
	}
	return &SyncPlan{
		PeerID:         peer.ID,
		NewEpoch:       p.newEpoch,
		TargetLastZXID: target,
		Instructions: []SyncInstruction{{
			Op:       SNAP,
			Boundary: target,
			Snapshot: snapshot,
			Reason:   reason,
		}},
	}, nil
}

// reconcileCommittedPrefix walks the peer log in order and returns the last
// matching ZXID and the first peer ZXID that is absent or payload-different.
func reconcileCommittedPrefix(leaderCommitted, peerEntries []Entry) (commonThrough ZXID, divergenceAt ZXID) {
	leaderByZXID := make(map[ZXID]Entry, len(leaderCommitted))
	for _, entry := range leaderCommitted {
		leaderByZXID[entry.ZXID] = entry
	}
	commonThrough = InvalidZXID
	for _, peerEntry := range peerEntries {
		leaderEntry, ok := leaderByZXID[peerEntry.ZXID]
		if !ok || !peerEntry.Equal(leaderEntry) {
			return commonThrough, peerEntry.ZXID
		}
		commonThrough = peerEntry.ZXID
	}
	return commonThrough, InvalidZXID
}

func validateOrderedEntries(entries []Entry) error {
	seen := make(map[ZXID]struct{}, len(entries))
	for i, entry := range entries {
		if !entry.ZXID.ValidTransaction() {
			return fmt.Errorf("%w: invalid zxid %s", ErrInvalidArgument, entry.ZXID)
		}
		if _, duplicate := seen[entry.ZXID]; duplicate {
			return fmt.Errorf("%w: duplicate zxid %s", ErrConflictZXID, entry.ZXID)
		}
		seen[entry.ZXID] = struct{}{}
		if i > 0 && CompareZXID(entry.ZXID, entries[i-1].ZXID) <= 0 {
			return fmt.Errorf("%w: %s follows %s", ErrNonMonotonicZXID, entry.ZXID, entries[i-1].ZXID)
		}
	}
	return nil
}

// SortPlansByPeer is a small deterministic helper for tests and operators.
func SortPlansByPeer(plans []*SyncPlan) {
	sort.Slice(plans, func(i, j int) bool { return plans[i].PeerID < plans[j].PeerID })
}
