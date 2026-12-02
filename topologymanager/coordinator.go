package topologymanager

import (
	"fmt"
	"sort"
	"strings"
)

// Candidate is one Cartesian combination of provider hints and its merged
// NUMA affinity.
type Candidate struct {
	// Ordinal is the zero-based enumeration order.
	Ordinal int

	// Affinity is the bitwise intersection of selected hint masks.
	Affinity Mask

	// Preferred is true only when every selected hint is Preferred and the
	// merged mask is non-zero.
	Preferred bool

	// NodeCount is Affinity.Count().
	NodeCount int

	// Combination contains the selected hint index for each provider.
	Combination []int

	// Selections maps provider ID to the selected hint.
	Selections map[string]Hint
}

// Clone returns a deep-ish copy safe for callers that retain the candidate.
func (c Candidate) Clone() Candidate {
	clone := c
	clone.Combination = append([]int(nil), c.Combination...)
	clone.Selections = make(map[string]Hint, len(c.Selections))
	for providerID, hint := range c.Selections {
		clone.Selections[providerID] = hint
	}
	return clone
}

// Rejection describes why a policy refused a decision.
type Rejection struct {
	Policy          Policy
	Reason          string
	Affinity        Mask
	CandidateCount  int
	PreferredCount  int
	SingleNodeCount int
}

func (r *Rejection) Error() string {
	if r == nil {
		return ErrTopologyRejected.Error()
	}
	return fmt.Sprintf("%s: %s", r.Policy, r.Reason)
}

// Decision is the result of topology coordination and policy admission.
type Decision struct {
	Policy   Policy
	Scope    Scope
	TargetID string

	// Admitted is false when the configured policy rejects the best legal
	// alignment.
	Admitted bool

	// Affinity is the mask selected for provider allocation.
	Affinity Mask

	// Preferred reports whether Affinity is a Preferred merged combination.
	Preferred bool

	// Selected is the candidate chosen by the active policy.
	Selected *Candidate

	// Best is the narrowest compatible candidate, with Preferred used as a
	// tie-breaker.
	Best *Candidate

	// OptimalPreferred is the minimum-node Preferred candidate.
	OptimalPreferred *Candidate

	// BestSingleNode is the best candidate containing exactly one NUMA node.
	BestSingleNode *Candidate

	// Candidates contains every enumerated combination in deterministic rank
	// order after Evaluate sorts it.
	Candidates []Candidate

	// CombinationCount is the number of Cartesian combinations enumerated.
	CombinationCount int

	// Reason is a human-readable admission explanation.
	Reason string

	// Rejection is non-nil when Admitted is false.
	Rejection *Rejection
}

// AdmissionError wraps a rejected Decision for callers that prefer errors.
type AdmissionError struct {
	Decision *Decision
}

func (e *AdmissionError) Error() string {
	if e == nil || e.Decision == nil {
		return ErrTopologyRejected.Error()
	}
	return e.Decision.Reason
}

// Unwrap returns ErrTopologyRejected.
func (e *AdmissionError) Unwrap() error {
	return ErrTopologyRejected
}

// Coordinator is the stateless topology optimization and policy engine.
type Coordinator struct {
	policy Policy
}

// NewCoordinator creates a coordinator for policy.
func NewCoordinator(policy Policy) (*Coordinator, error) {
	if !policy.Valid() {
		return nil, fmt.Errorf("%w: %q", ErrInvalidPolicy, policy)
	}
	return &Coordinator{policy: policy}, nil
}

// MustNewCoordinator creates a coordinator or panics for an invalid policy.
func MustNewCoordinator(policy Policy) *Coordinator {
	coordinator, err := NewCoordinator(policy)
	if err != nil {
		panic(err)
	}
	return coordinator
}

// Policy returns the active policy.
func (c *Coordinator) Policy() Policy {
	return c.policy
}

// Evaluate enumerates all combinations for providers and applies the
// coordinator policy. Invalid input returns a Go error; a policy rejection is
// returned as a Decision with Admitted=false and no error.
func (c *Coordinator) Evaluate(scope Scope, targetID string, providers []ProviderHints) (*Decision, error) {
	if !scope.Valid() {
		return nil, fmt.Errorf("%w: %q", ErrInvalidScope, scope)
	}
	if err := validateProviders(providers); err != nil {
		return nil, err
	}

	candidates, err := EnumerateCandidates(providers)
	if err != nil {
		return nil, err
	}
	sortCandidates(candidates)

	decision := &Decision{
		Policy:           c.policy,
		Scope:            scope,
		TargetID:         targetID,
		Candidates:       candidates,
		CombinationCount: len(candidates),
		Best:             candidatePointer(candidates, bestCandidateIndex(candidates)),
		OptimalPreferred: candidatePointer(candidates, bestPreferredIndex(candidates)),
		BestSingleNode:   candidatePointer(candidates, bestSingleNodeIndex(candidates)),
	}

	selected, admitted, reason, rejection := c.selectDecision(decision)
	decision.Selected = selected
	if selected != nil {
		decision.Affinity = selected.Affinity
		decision.Preferred = selected.Preferred
	}
	decision.Admitted = admitted
	decision.Reason = reason
	decision.Rejection = rejection
	return decision, nil
}

func (c *Coordinator) selectDecision(decision *Decision) (*Candidate, bool, string, *Rejection) {
	counts := rejectionCounts(decision.Candidates)

	switch c.policy {
	case PolicyNone:
		selected := decision.OptimalPreferred
		if selected == nil {
			selected = decision.Best
		}
		return selected, true, "none policy does not enforce NUMA alignment; optimal affinity is advisory", nil

	case PolicyBestEffort:
		selected := decision.Best
		if selected == nil {
			return nil, false, "no topology hint combinations were generated", &Rejection{
				Policy: c.policy, Reason: "no topology hint combinations were generated",
				CandidateCount: len(decision.Candidates),
			}
		}
		if selected.Preferred {
			return selected, true, fmt.Sprintf("best-effort selected Preferred %s covering %d NUMA node(s)", selected.Affinity, selected.NodeCount), nil
		}
		return selected, true, fmt.Sprintf("best-effort admitted non-Preferred %s covering %d NUMA node(s)", selected.Affinity, selected.NodeCount), nil

	case PolicyRestricted:
		selected := decision.OptimalPreferred
		if selected == nil {
			reason := "restricted policy requires a Preferred merged NUMA combination, but every combination is non-Preferred or has zero affinity"
			return nil, false, reason, &Rejection{
				Policy:         c.policy,
				Reason:         reason,
				CandidateCount: counts.total,
				PreferredCount: counts.preferred,
			}
		}
		return selected, true, fmt.Sprintf("restricted admitted optimal Preferred %s covering %d NUMA node(s)", selected.Affinity, selected.NodeCount), nil

	case PolicySingleNUMANode:
		selected := decision.BestSingleNode
		if selected == nil {
			reason := "single-numa-node policy requires all resources to align on exactly one NUMA node, but no merged combination has popcount 1"
			return nil, false, reason, &Rejection{
				Policy:          c.policy,
				Reason:          reason,
				CandidateCount:  counts.total,
				PreferredCount:  counts.preferred,
				SingleNodeCount: counts.single,
			}
		}
		preference := "Preferred"
		if !selected.Preferred {
			preference = "non-Preferred"
		}
		return selected, true, fmt.Sprintf("single-numa-node admitted %s nodes=%v (%s)", selected.Affinity, selected.Affinity.Nodes(), preference), nil

	default:
		reason := fmt.Errorf("%w: %q", ErrInvalidPolicy, c.policy).Error()
		return nil, false, reason, &Rejection{Policy: c.policy, Reason: reason}
	}
}

type candidateCounts struct {
	total     int
	preferred int
	single    int
}

func rejectionCounts(candidates []Candidate) candidateCounts {
	var counts candidateCounts
	for _, candidate := range candidates {
		counts.total++
		if candidate.Preferred {
			counts.preferred++
		}
		if candidate.Affinity.IsSingleNode() {
			counts.single++
		}
	}
	return counts
}

func validateProviders(providers []ProviderHints) error {
	if len(providers) == 0 {
		return fmt.Errorf("at least one HintProvider is required")
	}
	seen := make(map[string]struct{}, len(providers))
	for i, provider := range providers {
		providerID := strings.TrimSpace(provider.ProviderID)
		if providerID == "" {
			return fmt.Errorf("provider at index %d has an empty ProviderID", i)
		}
		if _, exists := seen[providerID]; exists {
			return fmt.Errorf("duplicate ProviderID %q; namespace container providers before pod aggregation", providerID)
		}
		seen[providerID] = struct{}{}
		if len(provider.Hints) == 0 {
			return fmt.Errorf("provider %q reported no topology hints", providerID)
		}
	}
	return nil
}

// EnumerateCandidates builds the Cartesian product of all provider hint
// lists and merges each tuple with bitwise AND.
func EnumerateCandidates(providers []ProviderHints) ([]Candidate, error) {
	if err := validateProviders(providers); err != nil {
		return nil, err
	}
	candidates := make([]Candidate, 0)
	combination := make([]int, len(providers))
	selections := make(map[string]Hint, len(providers))

	var enumerate func(depth int, merged Mask, preferred bool)
	enumerate = func(depth int, merged Mask, preferred bool) {
		if depth == len(providers) {
			affinity := merged
			isPreferred := preferred && !affinity.IsZero()
			candidate := Candidate{
				Ordinal:     len(candidates),
				Affinity:    affinity,
				Preferred:   isPreferred,
				NodeCount:   affinity.Count(),
				Combination: append([]int(nil), combination...),
				Selections:  cloneHintMap(selections),
			}
			candidates = append(candidates, candidate)
			return
		}

		provider := providers[depth]
		for hintIndex, hint := range provider.Hints {
			combination[depth] = hintIndex
			selections[provider.ProviderID] = hint

			nextMerged := hint.NUMANodeAffinity
			if depth > 0 {
				nextMerged = merged.Intersect(hint.NUMANodeAffinity)
			}
			enumerate(depth+1, nextMerged, preferred && hint.Preferred)
		}
		delete(selections, provider.ProviderID)
	}

	enumerate(0, 0, true)
	return candidates, nil
}

func cloneHintMap(source map[string]Hint) map[string]Hint {
	cloned := make(map[string]Hint, len(source))
	for providerID, hint := range source {
		cloned[providerID] = hint
	}
	return cloned
}

// CompareCandidates defines the deterministic optimization order: compatible
// masks first, fewer NUMA nodes, Preferred first, then lower mask and stable
// enumeration order.
func CompareCandidates(a, b Candidate) bool {
	aCompatible := !a.Affinity.IsZero()
	bCompatible := !b.Affinity.IsZero()
	if aCompatible != bCompatible {
		return aCompatible
	}
	if a.NodeCount != b.NodeCount {
		return a.NodeCount < b.NodeCount
	}
	if a.Preferred != b.Preferred {
		return a.Preferred
	}
	if a.Affinity != b.Affinity {
		return a.Affinity < b.Affinity
	}
	return a.Ordinal < b.Ordinal
}

func sortCandidates(candidates []Candidate) {
	sort.SliceStable(candidates, func(i, j int) bool {
		return CompareCandidates(candidates[i], candidates[j])
	})
}

func bestCandidateIndex(candidates []Candidate) int {
	if len(candidates) == 0 {
		return -1
	}
	best := 0
	for i := 1; i < len(candidates); i++ {
		if CompareCandidates(candidates[i], candidates[best]) {
			best = i
		}
	}
	return best
}

func bestPreferredIndex(candidates []Candidate) int {
	best := -1
	for i, candidate := range candidates {
		if !candidate.Preferred {
			continue
		}
		if best == -1 || CompareCandidates(candidate, candidates[best]) {
			best = i
		}
	}
	return best
}

func bestSingleNodeIndex(candidates []Candidate) int {
	best := -1
	for i, candidate := range candidates {
		if !candidate.Affinity.IsSingleNode() {
			continue
		}
		if best == -1 || CompareCandidates(candidate, candidates[best]) {
			best = i
		}
	}
	return best
}

func candidatePointer(candidates []Candidate, index int) *Candidate {
	if index < 0 || index >= len(candidates) {
		return nil
	}
	candidate := candidates[index].Clone()
	return &candidate
}

// OptimalAffinity is a convenience function for the core requirement:
// enumerate all combinations, merge masks, and return the minimum-node
// Preferred candidate.
func OptimalAffinity(providers []ProviderHints) (*Candidate, error) {
	candidates, err := EnumerateCandidates(providers)
	if err != nil {
		return nil, err
	}
	index := bestPreferredIndex(candidates)
	if index < 0 {
		index = bestCandidateIndex(candidates)
	}
	if index < 0 {
		return nil, fmt.Errorf("no topology candidates")
	}
	candidate := candidates[index].Clone()
	return &candidate, nil
}
