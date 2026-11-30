package vexlink

import "fmt"

// Verdict values returned for a configuration or the whole artifact.
const (
	// VerdictNotAffected is accepted only when every allowed, linkable
	// configuration and every legal weak binding cannot reach a marked object.
	VerdictNotAffected = "not_affected"
	// VerdictAffected means at least one legal binding reaches a marked id.
	VerdictAffected = "affected"
	// VerdictUnknown means a legal, linkable configuration lacks signed
	// evidence. Missing evidence must never be reported as unreachable.
	VerdictUnknown = "unknown"
	// VerdictNotLinkable means the configuration cannot be linked at all; it
	// is reported separately and cannot be an accepted deployment.
	VerdictNotLinkable = "not_linkable"
	// VerdictDisallowed means the deployer does not allow the configuration.
	VerdictDisallowed = "disallowed"
)

// ConditionalTrace records how one conditional reference was evaluated.
type ConditionalTrace struct {
	Source ObjectID `json:"source"`
	Name   string   `json:"name"`
	When   string   `json:"when"`
	Active bool     `json:"active"`
}

// ExtractionStep is one member extraction during the ordered group scans.
type ExtractionStep struct {
	GroupIndex   int    `json:"group_index"`
	ArchiveID    string `json:"archive_id"`
	MemberIndex  int    `json:"member_index"`
	MemberDigest Hex    `json:"member_digest"`
	ResolvedBy   string `json:"resolved_symbol"`
}

// BindingCase is one complete legal binding (weak and choose-one choices).
type BindingCase struct {
	CaseID          int               `json:"case_id"`
	SymbolProviders map[string]string `json:"symbol_providers"`
	ReachedObjects  []string          `json:"reached_objects"`
	ReachedMarked   []string          `json:"reached_marked"`
	GroupSelections map[string]string `json:"group_selections"`
	WeakSelections  map[string]string `json:"weak_selections"`
}

// ConfigResult is the independently re-checkable outcome for one config.
type ConfigResult struct {
	ConfigDigest     Hex                `json:"config_digest"`
	ConfigName       string             `json:"config_name"`
	Allowed          bool               `json:"allowed"`
	Verdict          string             `json:"verdict"`
	Reasons          []string           `json:"reasons"`
	ConditionTrace   []ConditionalTrace `json:"condition_trace"`
	Extraction       []ExtractionStep   `json:"extraction"`
	ExtractedObjects []ObjectID         `json:"extracted_objects"`
	BindingCases     []BindingCase      `json:"binding_cases"`
	EvidenceGaps     []string           `json:"evidence_gaps"`
}

type extractedMember struct {
	archiveID    string
	memberIndex  int
	memberDigest Hex
	objectID     ObjectID
	summary      *ObjectSummary
}

type linkState struct {
	bundle           *verifiedBundle
	cfg              *CandidateConfig
	allowed          bool
	marked           map[string]ObjectID
	steps            []ExtractionStep
	conditions       []ConditionalTrace
	gaps             []string
	extracted        map[string]*extractedMember
	pendingStrong    map[string]bool
	pendingWeak      map[string]bool
	unresolvedStrong map[string]bool
}

func newLinkState(b *verifiedBundle, cfg *CandidateConfig, allowed bool, marked []ObjectID) *linkState {
	markedSet := make(map[string]ObjectID, len(marked))
	for _, id := range marked {
		markedSet[id.Key()] = id
	}
	return &linkState{
		bundle:           b,
		cfg:              cfg,
		allowed:          allowed,
		marked:           markedSet,
		extracted:        map[string]*extractedMember{},
		pendingStrong:    map[string]bool{},
		pendingWeak:      map[string]bool{},
		unresolvedStrong: map[string]bool{},
	}
}

func (s *linkState) addEntry(root EntryRef) error {
	active, err := s.evalCond(root.Name, root.When, ObjectID{})
	if err != nil {
		return err
	}
	if !active {
		return nil
	}
	if root.Kind == RefWeak {
		s.pendingWeak[root.Name] = true
		return nil
	}
	s.pendingStrong[root.Name] = true
	return nil
}

// evalCond evaluates a conditional reference and always records the decision,
// giving the verifier an explicit condition-consistency audit trail.
func (s *linkState) evalCond(name, when string, sourceID ObjectID) (bool, error) {
	if when == "" {
		return true, nil
	}
	active, err := ConditionActive(when, s.cfg.Tags)
	if err != nil {
		return false, fmt.Errorf("config %s: condition %q: %w", s.cfg.Name, when, err)
	}
	s.conditions = append(s.conditions, ConditionalTrace{
		Source: sourceID,
		Name:   name,
		When:   when,
		Active: active,
	})
	return active, nil
}
