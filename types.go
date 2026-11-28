// Package kip848 implements the server-side consumer group state machine
// introduced by Apache Kafka KIP-848.
//
// The coordinator owns the authoritative assignment for every member. It
// advances the group through target assignment epochs and only hands a
// partition to a new member after the previous owner has reported that the
// partition was revoked. Consequently, at no point can two members hold the
// same partition.
package kip848

import (
	"fmt"
	"sort"
	"strings"
	"time"
)

// TopicPartition identifies one partition of a topic.
type TopicPartition struct {
	Topic     string
	Partition int32
}

// TP is a short constructor for TopicPartition.
func TP(topic string, partition int32) TopicPartition {
	return TopicPartition{Topic: topic, Partition: partition}
}

// NewTopicPartition is an explicit constructor for TopicPartition.
func NewTopicPartition(topic string, partition int32) TopicPartition {
	return TopicPartition{Topic: topic, Partition: partition}
}

// String returns "topic-partition", which is also the conventional Kafka
// representation used by logs.
func (tp TopicPartition) String() string {
	return fmt.Sprintf("%s-%d", tp.Topic, tp.Partition)
}

// Less orders partitions by topic and then by partition number.
func (tp TopicPartition) Less(other TopicPartition) bool {
	if tp.Topic != other.Topic {
		return tp.Topic < other.Topic
	}
	return tp.Partition < other.Partition
}

// SortPartitions sorts a slice in place and returns it.
func SortPartitions(partitions []TopicPartition) []TopicPartition {
	sort.Slice(partitions, func(i, j int) bool {
		return partitions[i].Less(partitions[j])
	})
	return partitions
}

// PartitionSet is a set of topic partitions. It is the assignment
// representation used throughout the package.
type PartitionSet map[TopicPartition]struct{}

// Partitions and Assignment are aliases kept to make call sites read
// naturally.
type Partitions = PartitionSet
type Assignment = PartitionSet

// NewPartitionSet builds a set from individual partitions.
func NewPartitionSet(partitions ...TopicPartition) PartitionSet {
	set := make(PartitionSet, len(partitions))
	for _, tp := range partitions {
		set[tp] = struct{}{}
	}
	return set
}

// NewPartitions builds a set from a topic-to-partition-numbers map.
func NewPartitions(byTopic map[string][]int32) PartitionSet {
	set := make(PartitionSet)
	for topic, partitions := range byTopic {
		for _, partition := range partitions {
			set[TopicPartition{Topic: topic, Partition: partition}] = struct{}{}
		}
	}
	return set
}

// Add inserts a partition.
func (p PartitionSet) Add(tp TopicPartition) {
	p[tp] = struct{}{}
}

// AddAll inserts all partitions from another set.
func (p PartitionSet) AddAll(other PartitionSet) {
	for tp := range other {
		p[tp] = struct{}{}
	}
}

// Remove deletes a partition.
func (p PartitionSet) Remove(tp TopicPartition) {
	delete(p, tp)
}

// Contains reports whether the set contains tp.
func (p PartitionSet) Contains(tp TopicPartition) bool {
	_, ok := p[tp]
	return ok
}

// Has is an alias for Contains.
func (p PartitionSet) Has(tp TopicPartition) bool {
	return p.Contains(tp)
}

// Len returns the number of partitions.
func (p PartitionSet) Len() int {
	return len(p)
}

// Clone returns an independent copy.
func (p PartitionSet) Clone() PartitionSet {
	clone := make(PartitionSet, len(p))
	for tp := range p {
		clone[tp] = struct{}{}
	}
	return clone
}

// Sorted returns the partitions in deterministic topic/partition order.
func (p PartitionSet) Sorted() []TopicPartition {
	partitions := make([]TopicPartition, 0, len(p))
	for tp := range p {
		partitions = append(partitions, tp)
	}
	SortPartitions(partitions)
	return partitions
}

// List is an alias for Sorted.
func (p PartitionSet) List() []TopicPartition {
	return p.Sorted()
}

// Equal reports whether both sets contain the same partitions.
func (p PartitionSet) Equal(other PartitionSet) bool {
	if len(p) != len(other) {
		return false
	}
	for tp := range p {
		if _, ok := other[tp]; !ok {
			return false
		}
	}
	return true
}

// Subtract returns p - other.
func (p PartitionSet) Subtract(other PartitionSet) PartitionSet {
	result := make(PartitionSet)
	for tp := range p {
		if _, ok := other[tp]; !ok {
			result[tp] = struct{}{}
		}
	}
	return result
}

// Intersect returns the intersection of p and other.
func (p PartitionSet) Intersect(other PartitionSet) PartitionSet {
	result := make(PartitionSet)
	for tp := range p {
		if _, ok := other[tp]; ok {
			result[tp] = struct{}{}
		}
	}
	return result
}

// Subset reports whether every member of p is in other.
func (p PartitionSet) Subset(other PartitionSet) bool {
	for tp := range p {
		if _, ok := other[tp]; !ok {
			return false
		}
	}
	return true
}

func (p PartitionSet) String() string {
	parts := p.Sorted()
	names := make([]string, len(parts))
	for i, tp := range parts {
		names[i] = tp.String()
	}
	return "[" + strings.Join(names, " ") + "]"
}

// ByTopic groups partitions by topic. Partition numbers are sorted.
func (p PartitionSet) ByTopic() map[string][]int32 {
	result := make(map[string][]int32)
	for tp := range p {
		result[tp.Topic] = append(result[tp.Topic], tp.Partition)
	}
	for topic := range result {
		sort.Slice(result[topic], func(i, j int) bool {
			return result[topic][i] < result[topic][j]
		})
	}
	return result
}

// MemberState is the coordinator-visible state of a group member.
type MemberState uint8

const (
	// UNJOINED means that the member is not part of the group.
	UNJOINED MemberState = iota
	// ASSIGNING means that a target assignment exists but has not been
	// delivered to the member yet.
	ASSIGNING
	// RECONCILING means that the member has received an assignment epoch
	// but has not confirmed the resulting assignment.
	RECONCILING
	// STABLE means that the member confirmed exactly its target assignment.
	STABLE
	// UNREVOKED_PARTITIONS means that the member still holds partitions
	// which are absent from its target and must be revoked.
	UNREVOKED_PARTITIONS
	// UNRELEASED_PARTITIONS means that the member's target contains
	// partitions which are still held by another member and therefore have
	// not been released to it.
	UNRELEASED_PARTITIONS
	// FENCED means that the member has been replaced, evicted, or left and
	// may no longer mutate group state.
	FENCED
)

// Idiomatic aliases for the state constants.
const (
	StateUnjoined             = UNJOINED
	StateAssigning            = ASSIGNING
	StateReconciling          = RECONCILING
	StateStable               = STABLE
	StateUnrevokedPartitions  = UNREVOKED_PARTITIONS
	StateUnreleasedPartitions = UNRELEASED_PARTITIONS
	StateFenced               = FENCED
)

// Additional aliases used by some callers.
const (
	MemberStateUnjoined             = UNJOINED
	MemberStateAssigning            = ASSIGNING
	MemberStateReconciling          = RECONCILING
	MemberStateStable               = STABLE
	MemberStateUnrevokedPartitions  = UNREVOKED_PARTITIONS
	MemberStateUnreleasedPartitions = UNRELEASED_PARTITIONS
	MemberStateFenced               = FENCED
)

func (s MemberState) String() string {
	switch s {
	case UNJOINED:
		return "UNJOINED"
	case ASSIGNING:
		return "ASSIGNING"
	case RECONCILING:
		return "RECONCILING"
	case STABLE:
		return "STABLE"
	case UNREVOKED_PARTITIONS:
		return "UNREVOKED_PARTITIONS"
	case UNRELEASED_PARTITIONS:
		return "UNRELEASED_PARTITIONS"
	case FENCED:
		return "FENCED"
	default:
		return fmt.Sprintf("MemberState(%d)", uint8(s))
	}
}

// ParseMemberState parses the canonical state name.
func ParseMemberState(value string) (MemberState, error) {
	switch strings.ToUpper(strings.TrimSpace(value)) {
	case "UNJOINED":
		return UNJOINED, nil
	case "ASSIGNING":
		return ASSIGNING, nil
	case "RECONCILING":
		return RECONCILING, nil
	case "STABLE":
		return STABLE, nil
	case "UNREVOKED_PARTITIONS":
		return UNREVOKED_PARTITIONS, nil
	case "UNRELEASED_PARTITIONS":
		return UNRELEASED_PARTITIONS, nil
	case "FENCED":
		return FENCED, nil
	default:
		return UNJOINED, fmt.Errorf("kip848: unknown member state %q", value)
	}
}

// ErrorCode is a Kafka protocol error code.
type ErrorCode int16

const (
	ErrorNone                    ErrorCode = 0
	ErrorUnknownTopicOrPartition ErrorCode = 3
	ErrorIllegalGeneration       ErrorCode = 22
	ErrorUnknownMemberID         ErrorCode = 25
	ErrorInvalidRequest          ErrorCode = 42
	ErrorFencedMemberEpoch       ErrorCode = 110
)

// Kafka-style aliases.
const (
	NONE                       = ErrorNone
	UNKNOWN_TOPIC_OR_PARTITION = ErrorUnknownTopicOrPartition
	ILLEGAL_GENERATION         = ErrorIllegalGeneration
	UNKNOWN_MEMBER_ID          = ErrorUnknownMemberID
	INVALID_REQUEST            = ErrorInvalidRequest
	FENCED_MEMBER_EPOCH        = ErrorFencedMemberEpoch
)

func (c ErrorCode) String() string {
	switch c {
	case ErrorNone:
		return "NONE"
	case ErrorUnknownTopicOrPartition:
		return "UNKNOWN_TOPIC_OR_PARTITION"
	case ErrorIllegalGeneration:
		return "ILLEGAL_GENERATION"
	case ErrorUnknownMemberID:
		return "UNKNOWN_MEMBER_ID"
	case ErrorInvalidRequest:
		return "INVALID_REQUEST"
	case ErrorFencedMemberEpoch:
		return "FENCED_MEMBER_EPOCH"
	default:
		return fmt.Sprintf("ErrorCode(%d)", int16(c))
	}
}

// ProtocolError is returned for protocol-level rejections. The same code is
// also exposed in the corresponding response so callers can choose either
// style of handling.
type ProtocolError struct {
	Code    ErrorCode
	Message string
}

func (e *ProtocolError) Error() string {
	if e.Message == "" {
		return "kip848: " + e.Code.String()
	}
	return "kip848: " + e.Code.String() + ": " + e.Message
}

// Is allows errors.Is to compare protocol errors by code.
func (e *ProtocolError) Is(target error) bool {
	other, ok := target.(*ProtocolError)
	return ok && other.Code == e.Code
}

func protoError(code ErrorCode, format string, args ...any) *ProtocolError {
	return &ProtocolError{Code: code, Message: fmt.Sprintf(format, args...)}
}

// Strategy names a built-in assignor.
type Strategy string

const (
	// Uniform balances partitions across all eligible members while
	// preserving as much of the current assignment as possible.
	Uniform Strategy = "uniform"
	// Range assigns contiguous per-topic ranges to members in member ID
	// order while preserving existing ranges where possible.
	Range Strategy = "range"
)

// Aliases for callers that prefer explicit names.
const (
	StrategyUniform = Uniform
	StrategyRange   = Range
)

func (s Strategy) Valid() bool {
	return s == Uniform || s == Range
}

// MemberInfo is the assignor input for one member.
type MemberInfo struct {
	ID           string
	InstanceID   string
	Subscription []string
	Current      PartitionSet
}

// Subscribed reports whether the member subscribes to topic.
func (m MemberInfo) Subscribed(topic string) bool {
	for _, subscribed := range m.Subscription {
		if subscribed == topic {
			return true
		}
	}
	return false
}

// Assignor computes a target assignment. Implementations must assign every
// eligible partition to at most one member. The coordinator validates and
// repairs the result defensively.
type Assignor interface {
	Name() string
	Assign(members []MemberInfo, partitions []TopicPartition) map[string]PartitionSet
}

// Assign runs a named built-in assignor.
func Assign(strategy Strategy, members []MemberInfo, partitions []TopicPartition) (map[string]PartitionSet, error) {
	assignor, err := NewAssignor(strategy)
	if err != nil {
		return nil, err
	}
	return assignor.Assign(members, partitions), nil
}

// NewAssignor constructs one of the built-in assignors.
func NewAssignor(strategy Strategy) (Assignor, error) {
	switch Strategy(strings.ToLower(string(strategy))) {
	case Uniform:
		return UniformAssignor{}, nil
	case Range:
		return RangeAssignor{}, nil
	default:
		return nil, fmt.Errorf("kip848: unknown assignor strategy %q", strategy)
	}
}

// JoinRequest registers a member. Topics is the member subscription.
// Subscription is accepted as an alias for Topics and the two are merged.
type JoinRequest struct {
	GroupID        string
	MemberID       string
	InstanceID     string
	Topics         []string
	Subscription   []string
	SessionTimeout time.Duration
}

func (r JoinRequest) subscription() []string {
	seen := make(map[string]struct{}, len(r.Topics)+len(r.Subscription))
	for _, topic := range r.Topics {
		if topic != "" {
			seen[topic] = struct{}{}
		}
	}
	for _, topic := range r.Subscription {
		if topic != "" {
			seen[topic] = struct{}{}
		}
	}
	topics := make([]string, 0, len(seen))
	for topic := range seen {
		topics = append(topics, topic)
	}
	sort.Strings(topics)
	return topics
}

// JoinResponse describes the member's server-side view immediately after
// joining. The member must heartbeat before an assignment is delivered.
type JoinResponse struct {
	GroupID               string
	MemberID              string
	InstanceID            string
	MemberEpoch           int32
	GroupEpoch            int32
	TargetAssignmentEpoch int32
	State                 MemberState
	TargetAssignment      PartitionSet
	SessionTimeout        time.Duration
	ErrorCode             ErrorCode
}

// HeartbeatRequest reports a member's current epoch and the partitions it
// currently holds. The reported set is authoritative for revocation
// completion.
type HeartbeatRequest struct {
	GroupID         string
	MemberID        string
	MemberEpoch     int32
	OwnedPartitions PartitionSet
}

// HeartbeatResponse carries the coordinator's current view and any assignment
// delta. Revoked partitions must be dropped before the member reports again.
// PendingAssignment partitions are safe-target but still blocked by an old
// owner's unreleased hold.
type HeartbeatResponse struct {
	GroupID               string
	MemberID              string
	MemberEpoch           int32
	GroupEpoch            int32
	TargetAssignmentEpoch int32
	State                 MemberState
	Assignment            PartitionSet
	TargetAssignment      PartitionSet
	Added                 PartitionSet
	Revoked               PartitionSet
	PendingAssignment     PartitionSet
	PendingRevocation     PartitionSet
	ErrorCode             ErrorCode
}

// OffsetCommitRequest commits offsets for partitions held by the member. The
// member epoch must equal the coordinator's current epoch exactly.
type OffsetCommitRequest struct {
	GroupID     string
	MemberID    string
	MemberEpoch int32
	Offsets     map[TopicPartition]int64
	Metadata    string
}

// OffsetCommitResponse is atomic: either all partitions are accepted or none
// are. Partitions contains the per-partition error for diagnostics.
type OffsetCommitResponse struct {
	ErrorCode  ErrorCode
	Partitions map[TopicPartition]ErrorCode
}

// LeaveRequest removes a member voluntarily.
type LeaveRequest struct {
	GroupID  string
	MemberID string
}

// GroupSnapshot is a consistent, deep-copied view of the group.
type GroupSnapshot struct {
	GroupID               string
	GroupEpoch            int32
	TargetAssignmentEpoch int32
	Strategy              Strategy
	Members               []MemberSnapshot
	TargetAssignment      map[string]PartitionSet
	CommittedOffsets      map[TopicPartition]int64
	TopicPartitions       map[string]int
}

// MemberSnapshot is a deep copy of one member's state.
type MemberSnapshot struct {
	MemberID                    string
	InstanceID                  string
	State                       MemberState
	MemberEpoch                 int32
	Subscription                []string
	CurrentAssignment           PartitionSet
	TargetAssignment            PartitionSet
	PartitionsPendingRevocation PartitionSet
	PartitionsPendingAssignment PartitionSet
	LastHeartbeat               time.Time
	SessionTimeout              time.Duration
	Fenced                      bool
}

// EventType identifies a coordinator state transition.
type EventType string

const (
	EventMemberJoined            EventType = "member_joined"
	EventMemberLeft              EventType = "member_left"
	EventMemberFenced            EventType = "member_fenced"
	EventMemberEvicted           EventType = "member_evicted"
	EventStaticMemberTakeover    EventType = "static_member_takeover"
	EventTargetAssignmentUpdated EventType = "target_assignment_updated"
	EventPartitionAssigned       EventType = "partition_assigned"
	EventPartitionRevocation     EventType = "partition_revocation_requested"
	EventPartitionReleased       EventType = "partition_released"
	EventMemberWoken             EventType = "member_woken"
)

// Event is an immutable record of a coordinator transition. Partitions is
// populated for multi-partition events and Partition for single-partition
// events.
type Event struct {
	Type                  EventType
	Time                  time.Time
	GroupID               string
	GroupEpoch            int32
	TargetAssignmentEpoch int32
	MemberID              string
	OldMemberID           string
	InstanceID            string
	MemberEpoch           int32
	Partition             TopicPartition
	Partitions            []TopicPartition
}
