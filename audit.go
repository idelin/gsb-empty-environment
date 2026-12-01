package cooperative

import (
	"fmt"
	"sort"
)

// InvariantError describes a safety or convergence violation discovered by the
// auditor.
type InvariantError struct {
	Kind      string
	Partition Partition
	Members   []string
	Detail    string
}

func (e *InvariantError) Error() string {
	if e.Partition.Topic != "" {
		return fmt.Sprintf("cooperative: invariant %s violated for %s: %s",
			e.Kind, e.Partition, e.Detail)
	}
	return fmt.Sprintf("cooperative: invariant %s violated: %s", e.Kind, e.Detail)
}

// Unwrap makes errors.Is(err, ErrInvariantViolation) work.
func (e *InvariantError) Unwrap() error {
	return ErrInvariantViolation
}

// AuditOwnership checks the core safety invariant: no partition appears under
// two active members. A member may temporarily still claim a topic after an
// unsubscribe; that stale claim is legal during the revocation phase and is
// cleaned up by the two-round protocol.
func AuditOwnership(assignment Assignment, members []Member, topics []TopicSpec) error {
	in, err := normalize(members, topics)
	if err != nil {
		return err
	}
	seen := make(map[Partition]string, len(in.allPartitions))
	memberIDs := make([]string, 0, len(assignment))
	for memberID := range assignment {
		memberIDs = append(memberIDs, memberID)
	}
	sort.Strings(memberIDs)
	for _, memberID := range memberIDs {
		partitions := copyPartitions(assignment[memberID])
		if _, exists := in.memberByID[memberID]; !exists {
			return &InvariantError{
				Kind:    "unknown-active-member",
				Members: []string{memberID},
				Detail:  "assignment contains a member that is not active",
			}
		}
		for _, partition := range partitions {
			topic, exists := in.topicByName[partition.Topic]
			if !exists {
				return &InvariantError{
					Kind:      "unknown-partition",
					Partition: partition,
					Members:   []string{memberID},
					Detail:    "assignment references an unknown topic",
				}
			}
			if partition.Index < 0 || partition.Index >= topic.PartitionCount {
				return &InvariantError{
					Kind:      "unknown-partition",
					Partition: partition,
					Members:   []string{memberID},
					Detail:    "assignment references a partition outside the topic range",
				}
			}
			if previous, exists := seen[partition]; exists {
				members := []string{previous, memberID}
				sort.Strings(members)
				return &InvariantError{
					Kind:      "double-ownership",
					Partition: partition,
					Members:   members,
					Detail:    "partition is owned by more than one active member",
				}
			}
			seen[partition] = memberID
		}
	}
	return nil
}

// AuditConvergence checks the final-state invariants: single ownership,
// complete assignment of every covered partition, subscription eligibility,
// and constrained balance. Rack preference is intentionally not a safety
// invariant because balance and stickiness can take precedence.
func AuditConvergence(assignment Assignment, members []Member, topics []TopicSpec) error {
	if err := AuditOwnership(assignment, members, topics); err != nil {
		return err
	}
	in, err := normalize(members, topics)
	if err != nil {
		return err
	}
	assignment = normalizeAssignment(assignment, in)

	seen := make(map[Partition]string, len(in.allPartitions))
	for _, memberID := range sortedMemberIDs(assignment, in.members) {
		partitions := copyPartitions(assignment[memberID])
		for _, partition := range partitions {
			if !in.subscribed(memberID, partition.Topic) {
				return &InvariantError{
					Kind:      "illegal-assignment",
					Partition: partition,
					Members:   []string{memberID},
					Detail:    "member does not subscribe to the partition topic",
				}
			}
			seen[partition] = memberID
		}
	}
	for _, partition := range in.allPartitions {
		if _, assigned := seen[partition]; !assigned {
			return &InvariantError{
				Kind:      "unassigned-partition",
				Partition: partition,
				Detail:    "partition is not assigned after convergence",
			}
		}
	}
	if !pairwiseBalanced(assignment, in) {
		return &InvariantError{
			Kind:   "unbalanced-assignment",
			Detail: "a legal partition transfer can still reduce a load difference greater than one",
		}
	}
	return nil
}

// Auditor is a reusable invariant checker. Embed it in a coordinator or call it
// explicitly after each phase of a larger test scenario.
type Auditor struct {
	RackAware bool
}

// AuditClaimOwnership applies generation fencing at the claim level. Lower
// generation zombie claims are stale and do not count as active ownership. Two
// claims at the same highest generation are ambiguous and fail the audit rather
// than silently creating a split-brain owner.
func AuditClaimOwnership(members []Member, topics []TopicSpec) error {
	in, err := normalize(members, topics)
	if err != nil {
		return err
	}
	claims := make(map[Partition]map[string]int64, len(in.allPartitions))
	for _, member := range in.members {
		if len(member.Subscriptions) == 0 {
			continue
		}
		for _, claim := range member.Owned {
			if !in.subscribed(member.ID, claim.Partition.Topic) {
				continue
			}
			if claims[claim.Partition] == nil {
				claims[claim.Partition] = make(map[string]int64)
			}
			claims[claim.Partition][member.ID] = claim.Generation
		}
	}
	for _, partition := range in.allPartitions {
		byMember, claimed := claims[partition]
		if !claimed {
			continue
		}
		var maxGeneration int64 = -1
		for _, generation := range byMember {
			if generation > maxGeneration {
				maxGeneration = generation
			}
		}
		var highest []string
		for memberID, generation := range byMember {
			if generation == maxGeneration {
				highest = append(highest, memberID)
			}
		}
		if len(highest) > 1 {
			sort.Strings(highest)
			return &InvariantError{
				Kind:      "ambiguous-generation-owner",
				Partition: partition,
				Members:   highest,
				Detail:    "more than one member claims the partition at the highest generation",
			}
		}
	}
	return nil
}

func sortedMemberIDs(assignment Assignment, members []Member) []string {
	ids := make([]string, 0, len(members))
	for _, member := range members {
		ids = append(ids, member.ID)
	}
	known := make(map[string]struct{}, len(members))
	for _, member := range members {
		known[member.ID] = struct{}{}
	}
	for memberID := range assignment {
		if _, exists := known[memberID]; !exists {
			ids = append(ids, memberID)
		}
	}
	sort.Strings(ids)
	return ids
}

// CheckOwnership audits an intermediate state. Unassigned partitions are
// allowed, duplicate ownership is not.
func (a Auditor) CheckOwnership(assignment Assignment, members []Member, topics []TopicSpec) error {
	return AuditOwnership(assignment, members, topics)
}

// CheckClaims audits generation-fenced claims during a protocol callback.
func (a Auditor) CheckClaims(members []Member, topics []TopicSpec) error {
	return AuditClaimOwnership(members, topics)
}

// CheckConvergence audits a settled two-round rebalance result.
func (a Auditor) CheckConvergence(assignment Assignment, members []Member, topics []TopicSpec) error {
	return AuditConvergence(assignment, members, topics)
}
