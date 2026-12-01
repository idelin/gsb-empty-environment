package cooperative

import (
	"context"
	"fmt"
	"sort"
)

// RebalancePlan is the deterministic output of the assignor before protocol
// execution. FirstRound contains only partitions a member already owns and is
// also in its target set. Additions and Deferred are identical views of
// partitions that must wait for the second round.
type RebalancePlan struct {
	Owners      map[Partition]OwnerInfo
	Target      Assignment
	FirstRound  Assignment
	SecondRound Assignment
	Revocations map[string][]Partition
	Additions   map[string][]Partition
	Deferred    map[string][]Partition
}

// PlanCooperativeRebalance computes the target assignment and splits it into a
// safe first round and a complete second round. No member is offered a partition
// that is still owned by another member in the first round.
func PlanCooperativeRebalance(members []Member, topics []TopicSpec, assignor Assignor) (RebalancePlan, error) {
	in, err := normalize(members, topics)
	if err != nil {
		return RebalancePlan{}, err
	}
	result, err := assignor.Evaluate(members, topics)
	if err != nil {
		return RebalancePlan{}, err
	}
	target := normalizeAssignment(result.Assignment, in)
	plan := RebalancePlan{
		Owners:      result.Owners,
		Target:      target,
		FirstRound:  make(Assignment, len(in.members)),
		SecondRound: target.Clone(),
		Revocations: make(map[string][]Partition, len(in.members)),
		Additions:   make(map[string][]Partition, len(in.members)),
		Deferred:    make(map[string][]Partition, len(in.members)),
	}
	targetSets := make(map[string]map[Partition]struct{}, len(in.members))
	for _, member := range in.members {
		plan.FirstRound[member.ID] = []Partition{}
		plan.Revocations[member.ID] = []Partition{}
		plan.Additions[member.ID] = []Partition{}
		plan.Deferred[member.ID] = []Partition{}
		targetSets[member.ID] = make(map[Partition]struct{}, len(target[member.ID]))
		for _, partition := range target[member.ID] {
			targetSets[member.ID][partition] = struct{}{}
		}
	}

	for _, member := range in.members {
		for _, claim := range member.Owned {
			if _, keep := targetSets[member.ID][claim.Partition]; keep {
				plan.FirstRound[member.ID] = append(plan.FirstRound[member.ID], claim.Partition)
			} else {
				plan.Revocations[member.ID] = append(plan.Revocations[member.ID], claim.Partition)
			}
		}
	}
	for _, member := range in.members {
		owned := make(map[Partition]struct{}, len(member.Owned))
		for _, claim := range member.Owned {
			owned[claim.Partition] = struct{}{}
		}
		for _, partition := range target[member.ID] {
			if _, alreadyOwned := owned[partition]; !alreadyOwned {
				plan.Additions[member.ID] = append(plan.Additions[member.ID], partition)
				plan.Deferred[member.ID] = append(plan.Deferred[member.ID], partition)
			}
		}
		SortPartitions(plan.FirstRound[member.ID])
		SortPartitions(plan.Revocations[member.ID])
		SortPartitions(plan.Additions[member.ID])
		SortPartitions(plan.Deferred[member.ID])
	}

	// A target partition may be retained by exactly its target member and no
	// one else. This catches duplicate stale claims before any callback runs.
	seen := make(map[Partition]string, len(in.allPartitions))
	for _, member := range in.members {
		for _, partition := range plan.FirstRound[member.ID] {
			if previous, exists := seen[partition]; exists {
				return RebalancePlan{}, &InvariantError{
					Kind:      "double-ownership",
					Partition: partition,
					Members:   []string{previous, member.ID},
					Detail:    "first round would assign a partition to two members",
				}
			}
			seen[partition] = member.ID
		}
	}
	return plan, nil
}

// MemberState is the state-machine state of a group member.
type MemberState int

const (
	// StateStable means the member has completed both cooperative rounds.
	StateStable MemberState = iota
	// StateRevoking means onPartitionsRevoked is currently executing.
	StateRevoking
	// StateAwaitingSecondJoin means revocation completed and the member is
	// waiting for the second JoinGroup round.
	StateAwaitingSecondJoin
	// StateAwaitingAssignment means the second JoinGroup completed and the
	// member is waiting for the atomic second-round assignment.
	StateAwaitingAssignment
	// StateClosed means the member left the group.
	StateClosed
)

// String returns a stable state name.
func (s MemberState) String() string {
	switch s {
	case StateStable:
		return "stable"
	case StateRevoking:
		return "revoking"
	case StateAwaitingSecondJoin:
		return "awaiting-second-join"
	case StateAwaitingAssignment:
		return "awaiting-assignment"
	case StateClosed:
		return "closed"
	default:
		return "unknown"
	}
}

// MemberCallbacks are the protocol hooks invoked by the coordinator.
type MemberCallbacks struct {
	// OnPartitionsRevoked runs before ownership is released. It is the member's
	// last chance to commit offsets.
	OnPartitionsRevoked func([]Partition) error
	// OnSecondJoin is invoked after all first-round revocations have completed.
	OnSecondJoin func() error
	// OnPartitionsAssigned runs only for newly acquired partitions in round two.
	OnPartitionsAssigned func([]Partition) error
}

// MemberSession is a member-side state machine managed by Coordinator.
type MemberSession struct {
	coordinator   *Coordinator
	id            string
	subscriptions []string
	rackID        string
	owned         map[Partition]Claim
	state         MemberState
	generation    int64
	callbacks     MemberCallbacks
}

// ID returns the stable member ID.
func (m *MemberSession) ID() string { return m.id }

// Subscriptions returns a copy of the member's current subscriptions.
func (m *MemberSession) Subscriptions() []string {
	out := make([]string, len(m.subscriptions))
	copy(out, m.subscriptions)
	return out
}

// RackID returns the member's rack.
func (m *MemberSession) RackID() string { return m.rackID }

// State returns the current member state.
func (m *MemberSession) State() MemberState { return m.state }

// Generation returns the generation of the member's latest completed assignment.
func (m *MemberSession) Generation() int64 { return m.generation }

// Owned returns the member's current claims in canonical order.
func (m *MemberSession) Owned() []Claim {
	claims := make([]Claim, 0, len(m.owned))
	for _, claim := range m.owned {
		claims = append(claims, claim)
	}
	sort.Slice(claims, func(i, j int) bool {
		return claims[i].Partition.Less(claims[j].Partition)
	})
	return claims
}

// Snapshot returns a Member suitable for the assignor and auditor.
func (m *MemberSession) Snapshot() Member {
	return Member{
		ID:            m.id,
		Subscriptions: m.Subscriptions(),
		RackID:        m.rackID,
		Owned:         m.Owned(),
	}
}

// SetSubscriptions updates subscriptions between completed rebalances.
func (m *MemberSession) SetSubscriptions(subscriptions []string) error {
	if m.state != StateStable {
		return fmt.Errorf("%w: cannot change subscriptions in state %s", ErrInvalidState, m.state)
	}
	topics := make(map[string]struct{}, len(subscriptions))
	for _, topic := range subscriptions {
		if _, exists := m.coordinator.topicByName[topic]; !exists {
			return fmt.Errorf("%w: member %q subscribes to %q", ErrUnknownTopic, m.id, topic)
		}
		topics[topic] = struct{}{}
	}
	unique := make([]string, 0, len(topics))
	for topic := range topics {
		unique = append(unique, topic)
	}
	sort.Strings(unique)
	m.subscriptions = unique
	return nil
}

// SetRackID updates a member's rack between completed rebalances.
func (m *MemberSession) SetRackID(rackID string) error {
	if m.state != StateStable {
		return fmt.Errorf("%w: cannot change rack in state %s", ErrInvalidState, m.state)
	}
	m.rackID = rackID
	return nil
}

// SetCallbacks installs protocol callbacks between completed rebalances.
func (m *MemberSession) SetCallbacks(callbacks MemberCallbacks) error {
	if m.state != StateStable {
		return fmt.Errorf("%w: cannot change callbacks in state %s", ErrInvalidState, m.state)
	}
	m.callbacks = callbacks
	return nil
}

// Coordinator manages active member sessions and executes exactly two
// cooperative rebalance phases: revoke first, then atomically assign the
// remaining target partitions.
type Coordinator struct {
	topics      []TopicSpec
	topicByName map[string]TopicSpec
	assignor    Assignor
	auditor     Auditor
	generation  int64
	rebalancing bool
	sessions    map[string]*MemberSession
}

// NewCoordinator creates a coordinator. Topic input is copied; the returned
// object is not safe for concurrent use.
func NewCoordinator(topics []TopicSpec, assignor Assignor) *Coordinator {
	copied := make([]TopicSpec, len(topics))
	topicByName := make(map[string]TopicSpec, len(topics))
	for index, topic := range topics {
		cp := topic
		if topic.Racks != nil {
			cp.Racks = make(map[int][]string, len(topic.Racks))
			for partition, racks := range topic.Racks {
				cp.Racks[partition] = append([]string(nil), racks...)
			}
		}
		copied[index] = cp
		topicByName[topic.Name] = cp
	}
	return &Coordinator{
		topics:      copied,
		topicByName: topicByName,
		assignor:    assignor,
		auditor:     Auditor{RackAware: assignor.RackAware},
		sessions:    make(map[string]*MemberSession),
	}
}

// Join adds a member session. A variadic callback argument is accepted for
// convenience; at most one MemberCallbacks value may be supplied.
func (c *Coordinator) Join(member Member, callbacks ...MemberCallbacks) (*MemberSession, error) {
	if c.rebalancing {
		return nil, fmt.Errorf("%w: member cannot join during rebalance", ErrInvalidState)
	}
	if len(callbacks) > 1 {
		return nil, fmt.Errorf("%w: at most one MemberCallbacks value is allowed", ErrInvalidInput)
	}
	if _, exists := c.sessions[member.ID]; exists {
		return nil, fmt.Errorf("%w: duplicate member ID %q", ErrInvalidInput, member.ID)
	}
	prospective := make([]Member, 0, len(c.sessions)+1)
	for _, session := range c.sessions {
		prospective = append(prospective, session.Snapshot())
	}
	prospective = append(prospective, member)
	if _, err := normalize(prospective, c.topics); err != nil {
		return nil, err
	}

	owned := make(map[Partition]Claim, len(member.Owned))
	for _, claim := range member.Owned {
		current, exists := owned[claim.Partition]
		if !exists || claim.Generation > current.Generation {
			owned[claim.Partition] = claim
		}
	}
	subscriptions := append([]string(nil), member.Subscriptions...)
	sort.Strings(subscriptions)
	session := &MemberSession{
		coordinator:   c,
		id:            member.ID,
		subscriptions: uniqueStrings(subscriptions),
		rackID:        member.RackID,
		owned:         owned,
		state:         StateStable,
	}
	if len(callbacks) == 1 {
		session.callbacks = callbacks[0]
	}
	c.sessions[member.ID] = session
	return session, nil
}

// Leave removes a member from the group. A later Rebalance distributes its
// partitions.
func (c *Coordinator) Leave(memberID string) error {
	if c.rebalancing {
		return fmt.Errorf("%w: member cannot leave during rebalance", ErrInvalidState)
	}
	session, exists := c.sessions[memberID]
	if !exists {
		return fmt.Errorf("%w: unknown member %q", ErrInvalidInput, memberID)
	}
	session.state = StateClosed
	delete(c.sessions, memberID)
	return nil
}

// Generation returns the coordinator's current rebalance generation.
func (c *Coordinator) Generation() int64 { return c.generation }

// RebalanceResult records both protocol phases and the final ownership.
type RebalanceResult struct {
	Generation int64
	Plan       RebalancePlan
	Revoked    map[string][]Partition
	Assigned   map[string][]Partition
	FirstRound Assignment
	Final      Assignment
	SecondJoin bool
	Rounds     int
	Target     Assignment
}

// Rebalance executes the strict two-round protocol. The method is synchronous:
// it completes every round-one revocation callback, triggers the second
// JoinGroup, and only then performs the atomic round-two assignment callbacks.
func (c *Coordinator) Rebalance(ctx context.Context) (RebalanceResult, error) {
	if err := ctx.Err(); err != nil {
		return RebalanceResult{}, err
	}
	if c.rebalancing {
		return RebalanceResult{}, fmt.Errorf("%w: rebalance already in progress", ErrInvalidState)
	}
	c.rebalancing = true
	defer func() { c.rebalancing = false }()

	members := c.memberSnapshots()
	if len(members) == 0 && len(c.topics) == 0 {
		c.generation++
		return RebalanceResult{
			Generation: c.generation,
			Plan: RebalancePlan{
				Target:      Assignment{},
				FirstRound:  Assignment{},
				SecondRound: Assignment{},
				Revocations: map[string][]Partition{},
				Additions:   map[string][]Partition{},
				Deferred:    map[string][]Partition{},
			},
			Revoked:    map[string][]Partition{},
			Assigned:   map[string][]Partition{},
			FirstRound: Assignment{},
			Final:      Assignment{},
			SecondJoin: true,
			Rounds:     2,
			Target:     Assignment{},
		}, nil
	}
	plan, err := PlanCooperativeRebalance(members, c.topics, c.assignor)
	if err != nil {
		return RebalanceResult{}, err
	}
	if err := c.auditor.CheckConvergence(plan.Target, members, c.topics); err != nil {
		return RebalanceResult{}, fmt.Errorf("cooperative: target audit failed: %w", err)
	}

	c.generation++
	result := RebalanceResult{
		Generation: c.generation,
		Plan:       plan,
		Revoked:    make(map[string][]Partition, len(members)),
		Assigned:   make(map[string][]Partition, len(members)),
		FirstRound: make(Assignment, len(members)),
		Final:      make(Assignment, len(members)),
		Rounds:     2,
		Target:     plan.Target.Clone(),
	}
	for _, member := range members {
		result.Revoked[member.ID] = []Partition{}
		result.Assigned[member.ID] = []Partition{}
	}

	// Round one: only revoke. No member receives a new partition in this phase.
	for _, member := range members {
		session := c.sessions[member.ID]
		session.state = StateAwaitingSecondJoin
		revoked := plan.Revocations[member.ID]
		if len(revoked) == 0 {
			continue
		}
		session.state = StateRevoking
		if session.callbacks.OnPartitionsRevoked != nil {
			if err := session.callbacks.OnPartitionsRevoked(copyPartitions(revoked)); err != nil {
				return RebalanceResult{}, fmt.Errorf("cooperative: revoke callback for member %q failed: %w", member.ID, err)
			}
		}
		for _, partition := range revoked {
			delete(session.owned, partition)
		}
		result.Revoked[member.ID] = copyPartitions(revoked)
		session.state = StateAwaitingSecondJoin
	}

	firstRound := c.currentAssignment(c.memberSnapshots())
	if err := c.auditor.CheckOwnership(firstRound, members, c.topics); err != nil {
		return RebalanceResult{}, fmt.Errorf("cooperative: post-revocation audit failed: %w", err)
	}
	result.FirstRound = firstRound
	firstRoundOwners := make(map[Partition]string, len(c.topics))
	for memberID, partitions := range firstRound {
		for _, partition := range partitions {
			firstRoundOwners[partition] = memberID
		}
	}
	for memberID, additions := range plan.Additions {
		for _, partition := range additions {
			if holder, stillHeld := firstRoundOwners[partition]; stillHeld {
				return RebalanceResult{}, &InvariantError{
					Kind:      "deferred-partition-held",
					Partition: partition,
					Members:   []string{holder, memberID},
					Detail:    "second-round partition is still owned after the revocation barrier",
				}
			}
		}
	}

	// The revocation barrier and the second JoinGroup. Until this point no new
	// partition has been offered to a target member.
	for _, member := range members {
		session := c.sessions[member.ID]
		session.state = StateAwaitingAssignment
		if session.callbacks.OnSecondJoin != nil {
			if err := session.callbacks.OnSecondJoin(); err != nil {
				return RebalanceResult{}, fmt.Errorf("cooperative: second join for member %q failed: %w", member.ID, err)
			}
		}
	}
	result.SecondJoin = true

	// Round two: validate the complete target as one atomic ownership map
	// before handing any deferred partition to a target member.
	if err := c.auditor.CheckConvergence(plan.Target, members, c.topics); err != nil {
		return RebalanceResult{}, fmt.Errorf("cooperative: pre-assignment audit failed: %w", err)
	}
	for _, member := range members {
		session := c.sessions[member.ID]
		additions := plan.Additions[member.ID]
		if len(additions) > 0 && session.callbacks.OnPartitionsAssigned != nil {
			if err := session.callbacks.OnPartitionsAssigned(copyPartitions(additions)); err != nil {
				return RebalanceResult{}, fmt.Errorf("cooperative: assignment callback for member %q failed: %w", member.ID, err)
			}
		}
		result.Assigned[member.ID] = copyPartitions(additions)
	}
	for _, member := range members {
		session := c.sessions[member.ID]
		nextOwned := make(map[Partition]Claim, len(plan.Target[member.ID]))
		for _, partition := range plan.Target[member.ID] {
			nextOwned[partition] = Claim{Partition: partition, Generation: c.generation}
		}
		session.owned = nextOwned
		session.generation = c.generation
		session.state = StateStable
	}

	final := c.currentAssignment(c.memberSnapshots())
	if err := c.auditor.CheckConvergence(final, c.memberSnapshots(), c.topics); err != nil {
		return RebalanceResult{}, fmt.Errorf("cooperative: final audit failed: %w", err)
	}
	result.Final = final
	return result, nil
}

func (c *Coordinator) memberSnapshots() []Member {
	members := make([]Member, 0, len(c.sessions))
	for _, session := range c.sessions {
		members = append(members, session.Snapshot())
	}
	sort.Slice(members, func(i, j int) bool { return members[i].ID < members[j].ID })
	return members
}

func (c *Coordinator) currentAssignment(members []Member) Assignment {
	assignment := make(Assignment, len(members))
	for _, member := range members {
		partitions := make([]Partition, 0, len(member.Owned))
		for _, claim := range member.Owned {
			partitions = append(partitions, claim.Partition)
		}
		SortPartitions(partitions)
		assignment[member.ID] = partitions
	}
	return assignment
}

func copyPartitions(partitions []Partition) []Partition {
	out := make([]Partition, len(partitions))
	copy(out, partitions)
	SortPartitions(out)
	return out
}

func uniqueStrings(values []string) []string {
	if len(values) < 2 {
		return values
	}
	out := values[:1]
	for _, value := range values[1:] {
		if value != out[len(out)-1] {
			out = append(out, value)
		}
	}
	return out
}
