package ice

import (
	"errors"
	"fmt"
	"sort"
	"sync"
)

// Role is the local ICE role.
type Role string

const (
	RoleControlling Role = "controlling"
	RoleControlled  Role = "controlled"
)

func (r Role) valid() bool {
	return r == RoleControlling || r == RoleControlled
}

// PairState is one of the five RFC 8445 candidate-pair states.
type PairState string

const (
	PairFrozen     PairState = "Frozen"
	PairWaiting    PairState = "Waiting"
	PairInProgress PairState = "In-Progress"
	PairSucceeded  PairState = "Succeeded"
	PairFailed     PairState = "Failed"
)

// ChecklistState is the aggregate Check List state.
type ChecklistState string

const (
	ChecklistRunning   ChecklistState = "Running"
	ChecklistCompleted ChecklistState = "Completed"
	ChecklistFailed    ChecklistState = "Failed"
)

// NominationMode selects regular or aggressive nomination behavior.
type NominationMode string

const (
	NominationRegular    NominationMode = "regular"
	NominationAggressive NominationMode = "aggressive"
)

var (
	// ErrNoEligibleCheck means no Waiting or triggered pair can be checked.
	ErrNoEligibleCheck = errors.New("ice: no eligible candidate pair")
	// ErrNoLocalCandidate means a remote candidate cannot be paired locally.
	ErrNoLocalCandidate = errors.New("ice: no compatible local candidate")
	// ErrInvalidTransition is returned for an illegal pair state transition.
	ErrInvalidTransition = errors.New("ice: invalid candidate-pair state transition")
)

// Pair is an ordered local/remote candidate pair and its state machine data.
type Pair struct {
	ID                  string
	StreamID            string
	Local               Candidate
	Remote              Candidate
	ComponentID         int
	Foundation          string
	Priority            uint64
	State               PairState
	Nominated           bool
	NominationConfirmed bool
	NominationMode      NominationMode
	CheckCount          int
}

// PairInfo is a lock-safe snapshot of a Pair.
type PairInfo struct {
	ID                  string
	State               PairState
	Priority            uint64
	ComponentID         int
	Foundation          string
	StreamID            string
	LocalEndpoint       Endpoint
	RemoteEndpoint      Endpoint
	Nominated           bool
	NominationConfirmed bool
	CheckCount          int
}

// PairPriority computes the RFC 8445 64-bit pair priority. G is the
// controlling candidate priority and D is the controlled candidate priority.
func PairPriority(role Role, local, remote Candidate) uint64 {
	g := uint64(local.Priority)
	d := uint64(remote.Priority)
	if role == RoleControlled {
		g, d = d, g
	}
	minPriority, maxPriority := g, d
	if g > d {
		minPriority, maxPriority = d, g
	}
	tieBreak := uint64(0)
	if g > d {
		tieBreak = 1
	}
	return (uint64(1)<<32)*minPriority + 2*maxPriority + tieBreak
}

// PairFoundation is the concatenated foundation of the two candidates.
func PairFoundation(localFoundation, remoteFoundation string) string {
	return localFoundation + "::" + remoteFoundation
}

// CheckListConfig configures one media-stream/component check list.
type CheckListConfig struct {
	StreamID              string
	Role                  Role
	TieBreaker            uint64
	IncludeCrossComponent bool
}

// CheckList is the sorted candidate-pair list and its five-state machine.
type CheckList struct {
	mu               sync.RWMutex
	StreamID         string
	Role             Role
	TieBreaker       uint64
	LocalCandidates  []Candidate
	RemoteCandidates []Candidate
	Pairs            []*Pair
	Triggered        []*Pair
	State            ChecklistState
	Selected         map[int]string
}

// NewCheckList deduplicates candidates, builds compatible pairs, sorts them by
// pair priority and applies the Foundation freeze initialization rule.
func NewCheckList(config CheckListConfig, localCandidates, remoteCandidates []Candidate) (*CheckList, error) {
	streamID := config.StreamID
	if streamID == "" {
		streamID = "default"
	}
	role := config.Role
	if !role.valid() {
		role = RoleControlling
	}

	localRaw := filterStreamCandidates(DeduplicateCandidates(localCandidates), streamID)
	remoteRaw := filterStreamCandidates(DeduplicateCandidates(remoteCandidates), streamID)
	local, err := normalizeCandidates(localRaw, streamID)
	if err != nil {
		return nil, fmt.Errorf("ice: invalid local candidate: %w", err)
	}
	remote, err := normalizeCandidates(remoteRaw, streamID)
	if err != nil {
		return nil, fmt.Errorf("ice: invalid remote candidate: %w", err)
	}

	cl := &CheckList{
		StreamID:         streamID,
		Role:             role,
		TieBreaker:       config.TieBreaker,
		LocalCandidates:  local,
		RemoteCandidates: remote,
		State:            ChecklistRunning,
		Selected:         make(map[int]string),
	}

	sequence := 0
	for _, localCandidate := range local {
		for _, remoteCandidate := range remote {
			if !config.IncludeCrossComponent && localCandidate.ComponentID != remoteCandidate.ComponentID {
				continue
			}
			sequence++
			componentID := localCandidate.ComponentID
			if remoteCandidate.ComponentID > componentID {
				componentID = remoteCandidate.ComponentID
			}
			cl.Pairs = append(cl.Pairs, &Pair{
				ID:          fmt.Sprintf("pair-%04d", sequence),
				StreamID:    streamID,
				Local:       localCandidate,
				Remote:      remoteCandidate,
				ComponentID: componentID,
				Foundation:  PairFoundation(localCandidate.Foundation, remoteCandidate.Foundation),
				Priority:    PairPriority(role, localCandidate, remoteCandidate),
				State:       PairFrozen,
			})
		}
	}

	sortPairsLocked(cl.Pairs)
	cl.initializeFreezeLocked()
	cl.reconcileLocked()
	return cl, nil
}

func filterStreamCandidates(candidates []Candidate, streamID string) []Candidate {
	result := make([]Candidate, 0, len(candidates))
	for _, candidate := range candidates {
		if candidate.StreamID == "" || candidate.StreamID == streamID {
			result = append(result, candidate)
		}
	}
	return result
}

func sortPairsLocked(pairs []*Pair) {
	sort.SliceStable(pairs, func(i, j int) bool {
		if pairs[i].Priority != pairs[j].Priority {
			return pairs[i].Priority > pairs[j].Priority
		}
		if pairs[i].ComponentID != pairs[j].ComponentID {
			return pairs[i].ComponentID < pairs[j].ComponentID
		}
		return pairs[i].ID < pairs[j].ID
	})
}

// initializeFreezeLocked makes the smallest-component pair for each unique
// pair Foundation Waiting; every other pair starts Frozen.
func (cl *CheckList) initializeFreezeLocked() {
	for _, pair := range cl.Pairs {
		pair.State = PairFrozen
	}
	selected := make(map[string]*Pair)
	for _, pair := range cl.Pairs {
		current, exists := selected[pair.Foundation]
		if !exists || pair.ComponentID < current.ComponentID ||
			(pair.ComponentID == current.ComponentID && pair.Priority > current.Priority) {
			selected[pair.Foundation] = pair
		}
	}
	for _, pair := range selected {
		pair.State = PairWaiting
	}
}

// PairInfos returns deterministic state snapshots in Check List order.
func (cl *CheckList) PairInfos() []PairInfo {
	cl.mu.RLock()
	defer cl.mu.RUnlock()
	result := make([]PairInfo, 0, len(cl.Pairs))
	for _, pair := range cl.Pairs {
		result = append(result, PairInfo{
			ID:                  pair.ID,
			State:               pair.State,
			Priority:            pair.Priority,
			ComponentID:         pair.ComponentID,
			Foundation:          pair.Foundation,
			StreamID:            pair.StreamID,
			LocalEndpoint:       pair.Local.Endpoint(),
			RemoteEndpoint:      pair.Remote.Endpoint(),
			Nominated:           pair.Nominated,
			NominationConfirmed: pair.NominationConfirmed,
			CheckCount:          pair.CheckCount,
		})
	}
	return result
}

// PairByID returns the mutable pair pointer. Callers should use state methods
// rather than mutating the returned pair directly.
func (cl *CheckList) PairByID(id string) (*Pair, bool) {
	cl.mu.RLock()
	defer cl.mu.RUnlock()
	for _, pair := range cl.Pairs {
		if pair.ID == id {
			return pair, true
		}
	}
	return nil, false
}

// State returns the aggregate checklist state.
func (cl *CheckList) StateValue() ChecklistState {
	cl.mu.RLock()
	defer cl.mu.RUnlock()
	return cl.State
}

// Counts returns the number of pairs in each state.
func (cl *CheckList) Counts() map[PairState]int {
	cl.mu.RLock()
	defer cl.mu.RUnlock()
	counts := make(map[PairState]int, 5)
	for _, pair := range cl.Pairs {
		counts[pair.State]++
	}
	return counts
}

// TriggeredIDs returns the current high-priority triggered queue.
func (cl *CheckList) TriggeredIDs() []string {
	cl.mu.RLock()
	defer cl.mu.RUnlock()
	ids := make([]string, 0, len(cl.Triggered))
	for _, pair := range cl.Triggered {
		ids = append(ids, pair.ID)
	}
	return ids
}

// QueueLength returns the triggered queue length.
func (cl *CheckList) QueueLength() int {
	cl.mu.RLock()
	defer cl.mu.RUnlock()
	return len(cl.Triggered)
}

// EnqueueTriggered places a pair at the tail of the triggered check queue.
// A Frozen pair is unfrozen to Waiting so it can be scheduled immediately.
func (cl *CheckList) EnqueueTriggered(id string) error {
	cl.mu.Lock()
	defer cl.mu.Unlock()
	pair, ok := cl.pairByIDLocked(id)
	if !ok {
		return fmt.Errorf("ice: unknown candidate pair %q", id)
	}
	for _, queued := range cl.Triggered {
		if queued.ID == id {
			return nil
		}
	}
	if pair.State == PairFrozen {
		pair.State = PairWaiting
	}
	cl.Triggered = append(cl.Triggered, pair)
	return nil
}

// NextEligiblePairID returns the highest-priority queue item: triggered
// checks first in FIFO order, then the highest-priority ordinary Waiting pair.
func (cl *CheckList) NextEligiblePairID() (string, bool) {
	cl.mu.Lock()
	defer cl.mu.Unlock()
	for len(cl.Triggered) > 0 {
		pair := cl.Triggered[0]
		if pair.State == PairWaiting || pair.State == PairFrozen {
			if pair.State == PairFrozen {
				pair.State = PairWaiting
			}
			return pair.ID, true
		}
		cl.Triggered = cl.Triggered[1:]
	}
	for _, pair := range cl.Pairs {
		if pair.State == PairWaiting {
			return pair.ID, true
		}
	}
	return "", false
}

// BeginCheck transitions a Waiting pair to In-Progress and removes it from
// the triggered queue.
func (cl *CheckList) BeginCheck(id string) (*Pair, error) {
	cl.mu.Lock()
	defer cl.mu.Unlock()
	pair, ok := cl.pairByIDLocked(id)
	if !ok {
		return nil, fmt.Errorf("ice: unknown candidate pair %q", id)
	}
	if pair.State != PairWaiting {
		return nil, fmt.Errorf("ice: pair %s is %s, not Waiting: %w", id, pair.State, ErrInvalidTransition)
	}
	pair.State = PairInProgress
	pair.CheckCount++
	cl.removeTriggeredLocked(id)
	return pair, nil
}

// MarkSucceeded transitions a check to Succeeded and propagates Foundation and
// media-stream unfreezing.
func (cl *CheckList) MarkSucceeded(id string) (*Pair, []*Pair, error) {
	cl.mu.Lock()
	defer cl.mu.Unlock()
	pair, ok := cl.pairByIDLocked(id)
	if !ok {
		return nil, nil, fmt.Errorf("ice: unknown candidate pair %q", id)
	}
	switch pair.State {
	case PairInProgress, PairWaiting, PairSucceeded:
	default:
		return nil, nil, fmt.Errorf("ice: pair %s cannot succeed from %s: %w", id, pair.State, ErrInvalidTransition)
	}
	pair.State = PairSucceeded
	unfrozen := cl.unfreezeAfterSuccessLocked(pair)
	cl.reconcileLocked()
	return pair, unfrozen, nil
}

// MarkFailed transitions an active or waiting pair to Failed.
func (cl *CheckList) MarkFailed(id string) (*Pair, error) {
	cl.mu.Lock()
	defer cl.mu.Unlock()
	pair, ok := cl.pairByIDLocked(id)
	if !ok {
		return nil, fmt.Errorf("ice: unknown candidate pair %q", id)
	}
	if pair.State == PairInProgress || pair.State == PairWaiting {
		pair.State = PairFailed
	}
	cl.removeTriggeredLocked(id)
	cl.reconcileLocked()
	return pair, nil
}

// RequeueAfterRoleConflict returns an In-Progress check to Waiting so the
// role-repaired Check List can send a fresh check.
func (cl *CheckList) RequeueAfterRoleConflict(id string) error {
	cl.mu.Lock()
	defer cl.mu.Unlock()
	pair, ok := cl.pairByIDLocked(id)
	if !ok {
		return fmt.Errorf("ice: unknown candidate pair %q", id)
	}
	if pair.State == PairInProgress {
		pair.State = PairWaiting
	}
	cl.removeTriggeredLocked(id)
	cl.reconcileLocked()
	return nil
}

// RequestNomination marks a succeeded pair as requested for regular nomination.
func (cl *CheckList) RequestNomination(id string, mode NominationMode) error {
	cl.mu.Lock()
	defer cl.mu.Unlock()
	pair, ok := cl.pairByIDLocked(id)
	if !ok {
		return fmt.Errorf("ice: unknown candidate pair %q", id)
	}
	if mode == NominationRegular && pair.State != PairSucceeded {
		return fmt.Errorf("ice: regular nomination requires Succeeded pair %s (state %s)", id, pair.State)
	}
	pair.Nominated = true
	pair.NominationMode = mode
	return nil
}

// ConfirmNomination marks a pair as nominated and confirmed for a component.
func (cl *CheckList) ConfirmNomination(id string) (*Pair, []*Pair, error) {
	cl.mu.Lock()
	defer cl.mu.Unlock()
	pair, ok := cl.pairByIDLocked(id)
	if !ok {
		return nil, nil, fmt.Errorf("ice: unknown candidate pair %q", id)
	}
	if pair.State == PairFailed {
		return nil, nil, fmt.Errorf("ice: cannot nominate failed pair %s", id)
	}
	pair.Nominated = true
	pair.NominationConfirmed = true
	var unfrozen []*Pair
	if pair.State != PairSucceeded {
		pair.State = PairSucceeded
		unfrozen = cl.unfreezeAfterSuccessLocked(pair)
	}
	cl.Selected[pair.ComponentID] = pair.ID
	cl.reconcileLocked()
	return pair, unfrozen, nil
}

// SetRole changes the local role and recomputes and re-sorts every pair priority.
func (cl *CheckList) SetRole(role Role) {
	cl.mu.Lock()
	defer cl.mu.Unlock()
	cl.Role = role
	for _, pair := range cl.Pairs {
		pair.Priority = PairPriority(role, pair.Local, pair.Remote)
	}
	sortPairsLocked(cl.Pairs)
	cl.reconcileLocked()
}

// FindInboundPair finds the pair matching an observed inbound source and the
// local destination endpoint. Source-only fallback is used for NAT mappings.
func (cl *CheckList) FindInboundPair(source, destination Endpoint) *Pair {
	cl.mu.RLock()
	defer cl.mu.RUnlock()
	var sourceFallback *Pair
	for _, pair := range cl.Pairs {
		if !pair.Remote.Endpoint().Equal(source) {
			continue
		}
		if destination.Port != 0 && pair.Local.Endpoint().Equal(destination) {
			return pair
		}
		if sourceFallback == nil {
			sourceFallback = pair
		}
	}
	return sourceFallback
}

// AddPeerReflexiveCandidate adds a newly learned prflx candidate and its pair
// with the local candidate at destination (or a same-component local candidate).
func (cl *CheckList) AddPeerReflexiveCandidate(candidate Candidate, destination Endpoint) (*Pair, bool, error) {
	cl.mu.Lock()
	defer cl.mu.Unlock()
	normalized, err := normalizeCandidate(candidate, cl.StreamID)
	if err != nil {
		return nil, false, err
	}
	for _, pair := range cl.Pairs {
		if pair.Remote.Type == normalized.Type && pair.Remote.Endpoint().Equal(normalized.Endpoint()) {
			return pair, false, nil
		}
	}

	cl.RemoteCandidates = append(cl.RemoteCandidates, normalized)
	local := cl.selectLocalCandidateLocked(normalized.ComponentID, destination)
	if local == nil {
		return nil, false, ErrNoLocalCandidate
	}
	pair := &Pair{
		ID:          fmt.Sprintf("pair-%04d", len(cl.Pairs)+1),
		StreamID:    cl.StreamID,
		Local:       *local,
		Remote:      normalized,
		ComponentID: local.ComponentID,
		Foundation:  PairFoundation(local.Foundation, normalized.Foundation),
		Priority:    PairPriority(cl.Role, *local, normalized),
		State:       PairWaiting,
	}
	cl.Pairs = append(cl.Pairs, pair)
	sortPairsLocked(cl.Pairs)
	cl.reconcileLocked()
	return pair, true, nil
}

func (cl *CheckList) selectLocalCandidateLocked(componentID int, destination Endpoint) *Candidate {
	if destination.Port != 0 {
		for i := range cl.LocalCandidates {
			if cl.LocalCandidates[i].Endpoint().Equal(destination) {
				return &cl.LocalCandidates[i]
			}
		}
	}
	for i := range cl.LocalCandidates {
		if cl.LocalCandidates[i].ComponentID == componentID {
			return &cl.LocalCandidates[i]
		}
	}
	if len(cl.LocalCandidates) > 0 {
		return &cl.LocalCandidates[0]
	}
	return nil
}

func (cl *CheckList) pairByIDLocked(id string) (*Pair, bool) {
	for _, pair := range cl.Pairs {
		if pair.ID == id {
			return pair, true
		}
	}
	return nil, false
}

func (cl *CheckList) removeTriggeredLocked(id string) {
	kept := cl.Triggered[:0]
	for _, pair := range cl.Triggered {
		if pair.ID != id {
			kept = append(kept, pair)
		}
	}
	cl.Triggered = kept
}

func (cl *CheckList) unfreezeAfterSuccessLocked(succeeded *Pair) []*Pair {
	unfrozen := make([]*Pair, 0)
	for _, pair := range cl.Pairs {
		if pair.State != PairFrozen {
			continue
		}
		if pair.Foundation == succeeded.Foundation || pair.StreamID == succeeded.StreamID {
			pair.State = PairWaiting
			unfrozen = append(unfrozen, pair)
		}
	}
	return unfrozen
}

func (cl *CheckList) reconcileLocked() {
	components := make(map[int]struct{})
	selected := make(map[int]string)
	for _, pair := range cl.Pairs {
		components[pair.ComponentID] = struct{}{}
		if pair.NominationConfirmed {
			selected[pair.ComponentID] = pair.ID
		}
	}
	cl.Selected = selected
	if len(components) > 0 && len(selected) == len(components) {
		cl.State = ChecklistCompleted
		return
	}
	for _, pair := range cl.Pairs {
		switch pair.State {
		case PairWaiting, PairInProgress, PairSucceeded:
			cl.State = ChecklistRunning
			return
		}
	}
	cl.State = ChecklistFailed
}
