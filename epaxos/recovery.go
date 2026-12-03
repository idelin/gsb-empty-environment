package epaxos

import (
	"fmt"
	"sort"
)

// RecoveryKind classifies the adjudication result for one explicit Prepare.
type RecoveryKind uint8

const (
	// RecoveryNoQuorum means no safe adjudication is possible yet.
	RecoveryNoQuorum RecoveryKind = iota
	// RecoveryCommitted means a Committed record was found and must be preserved.
	RecoveryCommitted
	// RecoveryAccepted means the highest-ballot Accepted record must be re-proposed.
	RecoveryAccepted
	// RecoveryPreAccepted means PreAccepted tuples must be merged into Slow Path.
	RecoveryPreAccepted
	// RecoveryEmpty means no replica has state for the instance.
	RecoveryEmpty
)

// String returns the recovery decision name.
func (k RecoveryKind) String() string {
	switch k {
	case RecoveryCommitted:
		return "Committed"
	case RecoveryAccepted:
		return "Accepted"
	case RecoveryPreAccepted:
		return "PreAcceptedMerged"
	case RecoveryEmpty:
		return "Empty"
	default:
		return "NoQuorum"
	}
}

// AttributeGroup is a set of replicas holding identical attributes.
type AttributeGroup struct {
	Attrs Attributes
	Nodes []NodeID
}

// RecoveryDecision is the deterministic takeover verdict.
type RecoveryDecision struct {
	Kind      RecoveryKind
	Required  int
	Replies   int
	OKReplies int
	Command   *Command
	Attrs     Attributes
	Ballot    Ballot
	Fast      bool
	Sources   []NodeID
	Groups    []AttributeGroup
	Reason    string
}

// AdjudicateRecovery applies the Explicit Prepare precedence rules:
//
//  1. A Committed record wins. A Fast-Path committed tuple is never merged,
//     re-proposed at a higher ballot, or overwritten.
//  2. Otherwise the Accepted record with the highest ballot wins.
//  3. Otherwise all PreAccepted tuples are merged by union deps / max seq.
//  4. If no record exists, the instance is empty.
//
// required is normally SlowQuorumSize(N).
func AdjudicateRecovery(required int, replies []PrepareResponse) (RecoveryDecision, error) {
	decision := RecoveryDecision{Required: required, Replies: len(replies)}
	if required <= 0 {
		decision.Reason = "invalid recovery quorum"
		return decision, fmt.Errorf("%w: required=%d", ErrNoRecoveryQuorum, required)
	}

	valid := make([]PrepareResponse, 0, len(replies))
	for _, reply := range replies {
		if reply.OK {
			valid = append(valid, reply)
		}
	}
	decision.OKReplies = len(valid)
	if len(valid) < required {
		decision.Kind = RecoveryNoQuorum
		decision.Reason = "explicit Prepare received fewer than slow quorum replies"
		return decision, ErrNoRecoveryQuorum
	}

	var fastCommitted, slowCommitted *InstanceView
	committedSources := make([]NodeID, 0)
	for _, reply := range valid {
		record := reply.Record
		if record == nil || record.Phase != PhaseCommitted {
			continue
		}
		committedSources = append(committedSources, reply.From)
		if record.FastPath {
			if fastCommitted != nil && !recoveryViewsCompatible(fastCommitted, record) {
				return decision, fmt.Errorf("%w: fast committed records differ", ErrConflictingRecoveryState)
			}
			fastCommitted = record
		} else {
			if slowCommitted != nil && !recoveryViewsCompatible(slowCommitted, record) {
				return decision, fmt.Errorf("%w: committed records differ", ErrConflictingRecoveryState)
			}
			slowCommitted = record
		}
	}

	committed := fastCommitted
	if committed == nil {
		committed = slowCommitted
	}
	if committed != nil {
		decision.Kind = RecoveryCommitted
		decision.Command = cloneCommand(committed.Command)
		decision.Attrs = committed.Attrs.Clone()
		decision.Ballot = committed.Ballot
		decision.Fast = committed.FastPath
		decision.Sources = sortedNodeIDs(committedSources)
		decision.Reason = "committed instance is immutable; replay Commit only"
		return decision, nil
	}

	var accepted *InstanceView
	acceptedSources := make([]NodeID, 0)
	for _, reply := range valid {
		record := reply.Record
		if record == nil || record.Phase != PhaseAccepted {
			continue
		}
		acceptedSources = append(acceptedSources, reply.From)
		if accepted == nil {
			accepted = record
			continue
		}
		comparison := CompareBallot(record.Ballot, accepted.Ballot)
		switch {
		case comparison > 0:
			accepted = record
		case comparison == 0 && !recoveryViewsCompatible(accepted, record):
			return decision, fmt.Errorf("%w: same-ballot Accepted records differ", ErrConflictingRecoveryState)
		}
	}

	if accepted != nil {
		decision.Kind = RecoveryAccepted
		decision.Command = cloneCommand(accepted.Command)
		decision.Attrs = accepted.Attrs.Clone()
		decision.Ballot = accepted.Ballot
		decision.Sources = sortedNodeIDs(acceptedSources)
		decision.Reason = "adopt highest-ballot Accepted tuple and re-run Accept"
		return decision, nil
	}

	preAccepted := make([]*InstanceView, 0)
	preSources := make([]NodeID, 0)
	for _, reply := range valid {
		record := reply.Record
		if record == nil || record.Phase != PhasePreAccepted {
			continue
		}
		preAccepted = append(preAccepted, record)
		preSources = append(preSources, reply.From)
	}

	if len(preAccepted) > 0 {
		command := preAccepted[0].Command
		parts := make([]Attributes, 0, len(preAccepted))
		groups := make(map[string]*AttributeGroup)
		for i, record := range preAccepted {
			if !CommandsEqual(command, record.Command) {
				return decision, fmt.Errorf("%w: PreAccepted commands differ for same instance", ErrConflictingRecoveryState)
			}
			attrs := record.Attrs
			parts = append(parts, attrs)
			key := attributeGroupKey(attrs)
			group, ok := groups[key]
			if !ok {
				group = &AttributeGroup{Attrs: attrs.Clone()}
				groups[key] = group
			}
			group.Nodes = append(group.Nodes, preSources[i])
		}

		decision.Groups = make([]AttributeGroup, 0, len(groups))
		for _, group := range groups {
			group.Nodes = sortedNodeIDs(group.Nodes)
			decision.Groups = append(decision.Groups, *group)
		}
		sort.Slice(decision.Groups, func(i, j int) bool {
			if len(decision.Groups[i].Nodes) != len(decision.Groups[j].Nodes) {
				return len(decision.Groups[i].Nodes) > len(decision.Groups[j].Nodes)
			}
			return attributeGroupKey(decision.Groups[i].Attrs) < attributeGroupKey(decision.Groups[j].Attrs)
		})

		decision.Kind = RecoveryPreAccepted
		decision.Command = cloneCommand(command)
		decision.Attrs = MergeAttributes(parts...)
		decision.Sources = sortedNodeIDs(preSources)
		decision.Reason = "merge all PreAccepted dependency attributes into Slow Path"
		return decision, nil
	}

	decision.Kind = RecoveryEmpty
	decision.Reason = "no replica has the instance; coordinator may abandon or no-op it"
	return decision, nil
}

func recoveryViewsCompatible(left, right *InstanceView) bool {
	if left == nil || right == nil {
		return left == right
	}
	return CommandsEqual(left.Command, right.Command) && left.Attrs.Equal(right.Attrs)
}

func sortedNodeIDs(nodes []NodeID) []NodeID {
	clone := append([]NodeID(nil), nodes...)
	sort.Slice(clone, func(i, j int) bool { return clone[i] < clone[j] })
	return clone
}

func attributeGroupKey(attrs Attributes) string {
	normalized := NormalizeAttributes(attrs)
	key := fmt.Sprintf("seq=%d", normalized.Seq)
	for _, dependency := range normalized.Deps {
		key += "|" + dependency.String()
	}
	return key
}
