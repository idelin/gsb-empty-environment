// Package cooperative implements a constrained, rack-aware sticky partition
// assignor and the two-round cooperative rebalance protocol introduced by
// Kafka KIP-429.
package cooperative

import (
	"errors"
	"fmt"
	"sort"
	"strings"
)

var (
	// ErrInvalidInput reports malformed members, topics, partitions, or racks.
	ErrInvalidInput = errors.New("cooperative: invalid input")
	// ErrUnknownTopic reports a subscription or claim for an unspecified topic.
	ErrUnknownTopic = errors.New("cooperative: unknown topic")
	// ErrNoSubscriber reports a partition-bearing topic that nobody subscribes to.
	ErrNoSubscriber = errors.New("cooperative: topic has partitions but no subscriber")
	// ErrUnsatisfiable reports that no legal assignment can be produced.
	ErrUnsatisfiable = errors.New("cooperative: assignment is unsatisfiable")
	// ErrInvariantViolation reports a broken ownership or convergence invariant.
	ErrInvariantViolation = errors.New("cooperative: invariant violation")
	// ErrInvalidState reports an illegal member or coordinator state transition.
	ErrInvalidState = errors.New("cooperative: invalid state transition")
)

// Partition identifies a topic partition. Index is zero based and must be in
// [0, TopicSpec.PartitionCount).
type Partition struct {
	Topic string
	Index int
}

// String renders a stable, human-readable partition identifier.
func (p Partition) String() string {
	return fmt.Sprintf("%s-%d", p.Topic, p.Index)
}

// Less provides the canonical deterministic partition ordering.
func (p Partition) Less(q Partition) bool {
	if p.Topic != q.Topic {
		return p.Topic < q.Topic
	}
	return p.Index < q.Index
}

// TopicSpec describes the partition count and optional replica rack layout of a
// topic. Racks maps a partition index to its replica rack IDs. The first rack ID
// is treated as the preferred rack; membership in any listed replica rack counts
// as a rack match.
type TopicSpec struct {
	Name           string
	PartitionCount int
	Racks          map[int][]string
}

// PartitionRacks returns a copy of the replica racks for a partition. It
// returns nil when rack information is unavailable.
func (t TopicSpec) PartitionRacks(index int) []string {
	racks := t.Racks[index]
	if len(racks) == 0 {
		return nil
	}
	out := make([]string, len(racks))
	copy(out, racks)
	return out
}

// Claim is a consumer's declaration that it currently owns a partition. If
// several active members claim the same partition, only the declaration with
// the highest Generation is considered the valid current owner. Generation ties
// are resolved deterministically in favor of the lexicographically smaller
// member ID.
type Claim struct {
	Partition  Partition
	Generation int64
}

// Member describes an active consumer-group member.
type Member struct {
	ID            string
	Subscriptions []string
	RackID        string
	Owned         []Claim
}

// OwnerInfo is the resolved valid owner of a partition.
type OwnerInfo struct {
	MemberID   string
	Generation int64
}

// Assignment maps member IDs to their assigned partitions. All exported
// functions return assignments with partitions sorted in canonical order.
type Assignment map[string][]Partition

// Clone returns a deep copy.
func (a Assignment) Clone() Assignment {
	if a == nil {
		return nil
	}
	out := make(Assignment, len(a))
	for memberID, partitions := range a {
		cp := make([]Partition, len(partitions))
		copy(cp, partitions)
		SortPartitions(cp)
		out[memberID] = cp
	}
	return out
}

// Counts returns the number of partitions assigned to each member.
func (a Assignment) Counts() map[string]int {
	out := make(map[string]int, len(a))
	for memberID, partitions := range a {
		out[memberID] = len(partitions)
	}
	return out
}

// SortPartitions sorts partitions in canonical order.
func SortPartitions(partitions []Partition) {
	sort.Slice(partitions, func(i, j int) bool {
		return partitions[i].Less(partitions[j])
	})
}

type normalizedInputs struct {
	members       []Member
	memberByID    map[string]Member
	topics        []TopicSpec
	topicByName   map[string]TopicSpec
	subscribers   map[string][]string
	allPartitions []Partition
}

func normalize(members []Member, topics []TopicSpec) (normalizedInputs, error) {
	var out normalizedInputs
	out.topicByName = make(map[string]TopicSpec, len(topics))
	out.topics = make([]TopicSpec, 0, len(topics))

	for _, topic := range topics {
		if topic.Name == "" {
			return out, fmt.Errorf("%w: topic name must not be empty", ErrInvalidInput)
		}
		if topic.Name != strings.TrimSpace(topic.Name) {
			return out, fmt.Errorf("%w: topic %q has surrounding whitespace", ErrInvalidInput, topic.Name)
		}
		if _, exists := out.topicByName[topic.Name]; exists {
			return out, fmt.Errorf("%w: duplicate topic %q", ErrInvalidInput, topic.Name)
		}
		if topic.PartitionCount < 0 {
			return out, fmt.Errorf("%w: topic %q has negative partition count", ErrInvalidInput, topic.Name)
		}
		for index := range topic.Racks {
			if index < 0 || index >= topic.PartitionCount {
				return out, fmt.Errorf(
					"%w: rack data for topic %q references partition %d outside [0,%d)",
					ErrInvalidInput, topic.Name, index, topic.PartitionCount,
				)
			}
		}
		if topic.Racks != nil {
			copiedRacks := make(map[int][]string, len(topic.Racks))
			for index, racks := range topic.Racks {
				cp := make([]string, len(racks))
				copy(cp, racks)
				copiedRacks[index] = cp
			}
			topic.Racks = copiedRacks
		}
		out.topicByName[topic.Name] = topic
		out.topics = append(out.topics, topic)
	}

	out.memberByID = make(map[string]Member, len(members))
	out.subscribers = make(map[string][]string, len(topics))
	out.members = make([]Member, 0, len(members))

	for _, raw := range members {
		if raw.ID == "" {
			return out, fmt.Errorf("%w: member ID must not be empty", ErrInvalidInput)
		}
		if raw.ID != strings.TrimSpace(raw.ID) {
			return out, fmt.Errorf("%w: member %q has surrounding whitespace", ErrInvalidInput, raw.ID)
		}
		if _, exists := out.memberByID[raw.ID]; exists {
			return out, fmt.Errorf("%w: duplicate member ID %q", ErrInvalidInput, raw.ID)
		}

		subs := make(map[string]struct{}, len(raw.Subscriptions))
		member := Member{
			ID:     raw.ID,
			RackID: raw.RackID,
		}
		for _, topicName := range raw.Subscriptions {
			if _, exists := out.topicByName[topicName]; !exists {
				return out, fmt.Errorf("%w: member %q subscribes to %q", ErrUnknownTopic, raw.ID, topicName)
			}
			if _, exists := subs[topicName]; exists {
				continue
			}
			subs[topicName] = struct{}{}
			member.Subscriptions = append(member.Subscriptions, topicName)
			out.subscribers[topicName] = append(out.subscribers[topicName], raw.ID)
		}
		sort.Strings(member.Subscriptions)

		claimsByPartition := make(map[Partition]int64, len(raw.Owned))
		for _, claim := range raw.Owned {
			topic, exists := out.topicByName[claim.Partition.Topic]
			if !exists {
				return out, fmt.Errorf("%w: claim for topic %q", ErrUnknownTopic, claim.Partition.Topic)
			}
			if claim.Partition.Index < 0 || claim.Partition.Index >= topic.PartitionCount {
				return out, fmt.Errorf(
					"%w: member %q claims %s outside [0,%d)",
					ErrInvalidInput, raw.ID, claim.Partition, topic.PartitionCount,
				)
			}
			if claim.Generation < 0 {
				return out, fmt.Errorf("%w: member %q claims %s with negative generation",
					ErrInvalidInput, raw.ID, claim.Partition)
			}
			if previous, exists := claimsByPartition[claim.Partition]; !exists || claim.Generation > previous {
				claimsByPartition[claim.Partition] = claim.Generation
			}
		}
		member.Owned = make([]Claim, 0, len(claimsByPartition))
		for partition, generation := range claimsByPartition {
			member.Owned = append(member.Owned, Claim{
				Partition:  partition,
				Generation: generation,
			})
		}
		sort.Slice(member.Owned, func(i, j int) bool {
			return member.Owned[i].Partition.Less(member.Owned[j].Partition)
		})

		out.members = append(out.members, member)
		out.memberByID[member.ID] = member
	}
	sort.Slice(out.members, func(i, j int) bool { return out.members[i].ID < out.members[j].ID })
	for topicName := range out.subscribers {
		sort.Strings(out.subscribers[topicName])
	}

	for _, topic := range out.topics {
		if topic.PartitionCount == 0 {
			continue
		}
		for index := 0; index < topic.PartitionCount; index++ {
			out.allPartitions = append(out.allPartitions, Partition{Topic: topic.Name, Index: index})
		}
	}
	sort.Slice(out.allPartitions, func(i, j int) bool {
		return out.allPartitions[i].Less(out.allPartitions[j])
	})
	return out, nil
}

func (in normalizedInputs) subscribed(memberID, topic string) bool {
	member := in.memberByID[memberID]
	for _, subscribed := range member.Subscriptions {
		if subscribed == topic {
			return true
		}
	}
	return false
}

func (in normalizedInputs) partitionRacks(partition Partition) []string {
	topic := in.topicByName[partition.Topic]
	return topic.PartitionRacks(partition.Index)
}

func (in normalizedInputs) rackMatches(memberID string, partition Partition) bool {
	member := in.memberByID[memberID]
	if member.RackID == "" {
		return false
	}
	for _, rack := range in.partitionRacks(partition) {
		if rack == member.RackID {
			return true
		}
	}
	return false
}

// ResolveOwners applies generation fencing to all active member claims. A claim
// is eligible only if its member still subscribes to the partition's topic.
// The highest generation wins; equal generations are resolved by member ID.
func ResolveOwners(members []Member, topics []TopicSpec) (map[Partition]OwnerInfo, error) {
	in, err := normalize(members, topics)
	if err != nil {
		return nil, err
	}
	owners := make(map[Partition]OwnerInfo, len(in.allPartitions))
	for _, member := range in.members {
		if len(member.Subscriptions) == 0 {
			continue
		}
		for _, claim := range member.Owned {
			if !in.subscribed(member.ID, claim.Partition.Topic) {
				continue
			}
			current, exists := owners[claim.Partition]
			if !exists ||
				claim.Generation > current.Generation ||
				(claim.Generation == current.Generation && member.ID < current.MemberID) {
				owners[claim.Partition] = OwnerInfo{
					MemberID:   member.ID,
					Generation: claim.Generation,
				}
			}
		}
	}
	return owners, nil
}
