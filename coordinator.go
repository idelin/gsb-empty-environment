package kip848

import (
	"fmt"
	"sort"
	"sync"
	"time"
)

const (
	// DefaultGroupID is used when no group ID is supplied.
	DefaultGroupID = "group"
	// DefaultSessionTimeout is the default session timeout for members that
	// do not specify one.
	DefaultSessionTimeout = 45 * time.Second
	maxPartitionCount     = int(^uint32(0) >> 1)
)

// Option configures a Coordinator.
type Option func(*Coordinator)

// WithGroupID sets the group ID owned by the coordinator.
func WithGroupID(groupID string) Option {
	return func(c *Coordinator) {
		if groupID != "" {
			c.groupID = groupID
		}
	}
}

// WithStrategy selects one of the built-in assignors.
func WithStrategy(strategy Strategy) Option {
	return func(c *Coordinator) {
		c.strategy = strategy
		c.assignor = nil
	}
}

// WithAssignor installs a custom assignor. It takes precedence over
// WithStrategy when it appears later in the option list.
func WithAssignor(assignor Assignor) Option {
	return func(c *Coordinator) {
		if assignor != nil {
			c.assignor = assignor
			if strategy := Strategy(assignor.Name()); strategy.Valid() {
				c.strategy = strategy
			}
		}
	}
}

// WithSessionTimeout sets the default session timeout.
func WithSessionTimeout(timeout time.Duration) Option {
	return func(c *Coordinator) {
		if timeout > 0 {
			c.defaultSessionTimeout = timeout
		}
	}
}

// WithClock injects a clock. It is primarily useful for deterministic
// session-timeout tests.
func WithClock(clock func() time.Time) Option {
	return func(c *Coordinator) {
		if clock != nil {
			c.clock = clock
		}
	}
}

// WithTopics seeds the topic partition metadata.
func WithTopics(topics map[string]int) Option {
	return func(c *Coordinator) {
		for topic, partitions := range topics {
			if topic != "" && partitions >= 0 && partitions <= maxPartitionCount {
				c.topicPartitions[topic] = partitions
			}
		}
	}
}

// WithTopic seeds one topic's partition count.
func WithTopic(topic string, partitions int) Option {
	return func(c *Coordinator) {
		if topic != "" && partitions >= 0 && partitions <= maxPartitionCount {
			c.topicPartitions[topic] = partitions
		}
	}
}

// Coordinator is a server-side KIP-848 group coordinator. All public methods
// are safe for concurrent use.
type Coordinator struct {
	mu sync.Mutex

	groupID               string
	groupEpoch            int32
	targetAssignmentEpoch int32
	strategy              Strategy
	assignor              Assignor
	topicPartitions       map[string]int
	defaultSessionTimeout time.Duration
	clock                 func() time.Time

	members     map[string]*member
	staticIndex map[string]string
	offsets     map[TopicPartition]int64
	events      []Event
	nextMember  int64
}

type member struct {
	id           string
	instanceID   string
	subscription []string

	epoch          int32
	held           PartitionSet
	heldSince      map[TopicPartition]int32
	target         PartitionSet
	deliveredEpoch int32
	reportedOwned  PartitionSet
	announcedRev   PartitionSet

	eligible       bool
	blocked        bool
	lastHeartbeat  time.Time
	sessionTimeout time.Duration
	fenced         bool
}

// NewCoordinator constructs a coordinator. The default strategy is Uniform,
// the default group ID is DefaultGroupID, and the default session timeout is
// DefaultSessionTimeout.
func NewCoordinator(options ...Option) *Coordinator {
	coordinator := &Coordinator{
		groupID:               DefaultGroupID,
		strategy:              Uniform,
		topicPartitions:       make(map[string]int),
		defaultSessionTimeout: DefaultSessionTimeout,
		clock:                 time.Now,
		members:               make(map[string]*member),
		staticIndex:           make(map[string]string),
		offsets:               make(map[TopicPartition]int64),
	}
	for _, option := range options {
		if option != nil {
			option(coordinator)
		}
	}
	if coordinator.assignor == nil {
		assignor, err := NewAssignor(coordinator.strategy)
		if err != nil {
			coordinator.strategy = Uniform
			assignor, _ = NewAssignor(Uniform)
		}
		coordinator.assignor = assignor
	}
	if coordinator.clock == nil {
		coordinator.clock = time.Now
	}
	return coordinator
}

// NewGroupCoordinator is a convenience constructor with an explicit group ID.
func NewGroupCoordinator(groupID string, options ...Option) *Coordinator {
	all := make([]Option, 0, len(options)+1)
	all = append(all, WithGroupID(groupID))
	all = append(all, options...)
	return NewCoordinator(all...)
}

// New is an alias for NewCoordinator.
func New(options ...Option) *Coordinator {
	return NewCoordinator(options...)
}

// Join registers a member. The returned member ID is server-generated when
// the request does not contain one. Static members are identified by
// InstanceID and seamlessly replace a live incarnation with the same ID.
func (c *Coordinator) Join(request JoinRequest) (JoinResponse, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	now := c.clock()
	c.expireLocked(now, true)

	if err := c.checkGroupLocked(request.GroupID); err != nil {
		return JoinResponse{GroupID: c.groupID, ErrorCode: errorCodeOf(err)}, err
	}

	topics := request.subscription()
	sessionTimeout := request.SessionTimeout
	if sessionTimeout <= 0 {
		sessionTimeout = c.defaultSessionTimeout
	}

	if request.InstanceID != "" {
		if response, handled, err := c.joinStaticLocked(request, topics, sessionTimeout, now); handled {
			return response, err
		}
	}

	if request.MemberID != "" {
		existing, ok := c.members[request.MemberID]
		if ok {
			if existing.fenced {
				err := protoError(ErrorFencedMemberEpoch, "member %s is fenced", request.MemberID)
				return JoinResponse{GroupID: c.groupID, MemberID: request.MemberID,
					ErrorCode: err.Code}, err
			}
			existing.lastHeartbeat = now
			existing.sessionTimeout = sessionTimeout
			if request.InstanceID != "" {
				if ownerID, exists := c.staticIndex[request.InstanceID]; exists && ownerID != existing.id {
					if owner, active := c.members[ownerID]; active && owner != nil && !owner.fenced {
						err := protoError(ErrorInvalidRequest,
							"instance ID %s is already owned by member %s",
							request.InstanceID, ownerID)
						return JoinResponse{GroupID: c.groupID, MemberID: existing.id,
							ErrorCode: err.Code}, err
					}
				}
				if existing.instanceID != "" && existing.instanceID != request.InstanceID &&
					c.staticIndex[existing.instanceID] == existing.id {
					delete(c.staticIndex, existing.instanceID)
				}
				existing.instanceID = request.InstanceID
				c.staticIndex[request.InstanceID] = existing.id
			}
			if !equalStrings(existing.subscription, topics) {
				existing.subscription = append([]string(nil), topics...)
				c.advanceGroupEpochLocked()
				c.recomputeTargetLocked(now)
			}
			c.reconcileLocked(now)
			c.syncRevocationEventsLocked(existing)
			return c.joinResponseLocked(existing), nil
		}
		if _, taken := c.members[request.MemberID]; taken {
			err := protoError(ErrorInvalidRequest, "member ID %s already exists", request.MemberID)
			return JoinResponse{GroupID: c.groupID, MemberID: request.MemberID,
				ErrorCode: err.Code}, err
		}
	}

	memberID := request.MemberID
	if memberID == "" {
		memberID = c.generateMemberIDLocked()
	}
	if request.InstanceID != "" {
		if existingID, ok := c.staticIndex[request.InstanceID]; ok {
			if existing, exists := c.members[existingID]; exists && !existing.fenced {
				err := protoError(ErrorInvalidRequest,
					"instance ID %s is already owned by member %s", request.InstanceID, existingID)
				return JoinResponse{GroupID: c.groupID, MemberID: memberID,
					ErrorCode: err.Code}, err
			}
		}
	}

	joined := &member{
		id:             memberID,
		instanceID:     request.InstanceID,
		subscription:   append([]string(nil), topics...),
		held:           make(PartitionSet),
		heldSince:      make(map[TopicPartition]int32),
		target:         make(PartitionSet),
		reportedOwned:  make(PartitionSet),
		announcedRev:   make(PartitionSet),
		eligible:       false,
		lastHeartbeat:  now,
		sessionTimeout: sessionTimeout,
	}
	c.members[memberID] = joined
	if request.InstanceID != "" {
		c.staticIndex[request.InstanceID] = memberID
	}

	c.advanceGroupEpochLocked()
	c.recomputeTargetLocked(now)
	c.reconcileLocked(now)
	// A brand-new member learns its first assignment through a heartbeat.
	joined.blocked = c.blockedPartitionsLocked(joined).Len() > 0
	joined.eligible = true
	c.emitLocked(Event{
		Type:       EventMemberJoined,
		Time:       now,
		MemberID:   memberID,
		InstanceID: request.InstanceID,
	})

	return c.joinResponseLocked(joined), nil
}

func (c *Coordinator) joinStaticLocked(
	request JoinRequest,
	topics []string,
	sessionTimeout time.Duration,
	now time.Time,
) (JoinResponse, bool, error) {
	oldID, ok := c.staticIndex[request.InstanceID]
	if !ok {
		return JoinResponse{}, false, nil
	}
	old, exists := c.members[oldID]
	if !exists || old == nil || old.fenced {
		return JoinResponse{}, false, nil
	}

	newID := request.MemberID
	if newID == "" {
		newID = c.generateMemberIDLocked()
	}
	if newID == oldID {
		// A static member reconnecting under the same member ID is a normal
		// refresh, not a takeover.
		old.lastHeartbeat = now
		old.sessionTimeout = sessionTimeout
		if len(topics) > 0 && !equalStrings(old.subscription, topics) {
			old.subscription = append([]string(nil), topics...)
			c.advanceGroupEpochLocked()
			c.recomputeTargetLocked(now)
		}
		old.eligible = true
		c.reconcileLocked(now)
		c.syncRevocationEventsLocked(old)
		return c.joinResponseLocked(old), true, nil
	}
	if other, exists := c.members[newID]; exists && other != nil && !other.fenced {
		err := protoError(ErrorInvalidRequest, "member ID %s is already active", newID)
		return JoinResponse{GroupID: c.groupID, MemberID: newID, ErrorCode: err.Code}, true, err
	}

	takeoverTopics := topics
	if len(takeoverTopics) == 0 {
		takeoverTopics = append([]string(nil), old.subscription...)
	}
	replacement := &member{
		id:             newID,
		instanceID:     request.InstanceID,
		subscription:   append([]string(nil), takeoverTopics...),
		epoch:          old.epoch,
		held:           old.held.Clone(),
		heldSince:      cloneEpochMap(old.heldSince),
		target:         old.target.Clone(),
		deliveredEpoch: old.deliveredEpoch,
		reportedOwned:  old.reportedOwned.Clone(),
		announcedRev:   old.announcedRev.Clone(),
		eligible:       true,
		blocked:        old.blocked,
		lastHeartbeat:  now,
		sessionTimeout: sessionTimeout,
	}

	// Fence the old incarnation before installing the replacement. Its
	// partitions are transferred, not revoked, so no migration occurs.
	old.fenced = true
	old.held = make(PartitionSet)
	old.heldSince = make(map[TopicPartition]int32)
	old.target = make(PartitionSet)
	old.reportedOwned = make(PartitionSet)
	old.announcedRev = make(PartitionSet)
	old.eligible = false
	old.blocked = false
	old.deliveredEpoch = 0
	old.sessionTimeout = 0

	c.members[newID] = replacement
	c.staticIndex[request.InstanceID] = newID

	if !equalStrings(old.subscription, takeoverTopics) {
		c.advanceGroupEpochLocked()
		c.recomputeTargetLocked(now)
		c.reconcileLocked(now)
	} else {
		// Keep the target assignment epoch unchanged. The group target is
		// identical; only the owner's member ID changed.
		c.reconcileLocked(now)
	}
	c.syncRevocationEventsLocked(replacement)

	c.emitLocked(Event{
		Type:        EventMemberFenced,
		Time:        now,
		MemberID:    oldID,
		OldMemberID: oldID,
		InstanceID:  request.InstanceID,
	})
	c.emitLocked(Event{
		Type:        EventStaticMemberTakeover,
		Time:        now,
		MemberID:    newID,
		OldMemberID: oldID,
		InstanceID:  request.InstanceID,
	})
	return c.joinResponseLocked(replacement), true, nil
}

func (c *Coordinator) joinResponseLocked(m *member) JoinResponse {
	return JoinResponse{
		GroupID:               c.groupID,
		MemberID:              m.id,
		InstanceID:            m.instanceID,
		MemberEpoch:           m.epoch,
		GroupEpoch:            c.groupEpoch,
		TargetAssignmentEpoch: c.targetAssignmentEpoch,
		State:                 c.memberStateLocked(m),
		TargetAssignment:      m.target.Clone(),
		SessionTimeout:        m.sessionTimeout,
		ErrorCode:             ErrorNone,
	}
}

// Heartbeat advances reconciliation for a member. The reported owned set is
// authoritative: omitting a revoked partition completes revocation and can
// unblock its new owner in this same call.
func (c *Coordinator) Heartbeat(request HeartbeatRequest) (HeartbeatResponse, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	now := c.clock()
	c.expireLocked(now, true)

	if err := c.checkGroupLocked(request.GroupID); err != nil {
		return HeartbeatResponse{GroupID: c.groupID, MemberID: request.MemberID,
			ErrorCode: errorCodeOf(err)}, err
	}
	m, ok := c.members[request.MemberID]
	if !ok {
		err := protoError(ErrorUnknownMemberID, "unknown member %s", request.MemberID)
		return HeartbeatResponse{GroupID: c.groupID, MemberID: request.MemberID,
			ErrorCode: err.Code}, err
	}
	if m.fenced {
		err := protoError(ErrorFencedMemberEpoch, "member %s is fenced", request.MemberID)
		response := c.heartbeatResponseLocked(m, nil)
		response.ErrorCode = err.Code
		return response, err
	}
	if request.MemberEpoch < 0 || request.MemberEpoch > m.epoch {
		err := protoError(ErrorFencedMemberEpoch,
			"member %s heartbeat epoch %d is ahead of coordinator epoch %d",
			request.MemberID, request.MemberEpoch, m.epoch)
		response := c.heartbeatResponseLocked(m, nil)
		response.ErrorCode = err.Code
		return response, err
	}

	reported := request.OwnedPartitions.Clone()
	if reported == nil {
		reported = make(PartitionSet)
	}
	if err := c.validateReportedLocked(m, reported); err != nil {
		response := c.heartbeatResponseLocked(m, reported)
		response.ErrorCode = errorCodeOf(err)
		return response, err
	}

	c.applyReportedLocked(m, reported, request.MemberEpoch, now)
	m.lastHeartbeat = now

	c.reconcileLocked(now)
	c.syncRevocationEventsLocked(m)
	return c.heartbeatResponseLocked(m, reported), nil
}

func (c *Coordinator) validateReportedLocked(m *member, reported PartitionSet) error {
	for _, tp := range reported.Sorted() {
		if !subscriptionContains(m.subscription, tp.Topic) {
			return protoError(ErrorInvalidRequest,
				"member %s reported unsubscribed partition %s", m.id, tp)
		}
		for _, other := range c.activeMembersLocked() {
			if other.id == m.id {
				continue
			}
			if other.held.Contains(tp) {
				return protoError(ErrorFencedMemberEpoch,
					"partition %s is still held by member %s", tp, other.id)
			}
		}
		if !m.held.Contains(tp) && !m.target.Contains(tp) {
			return protoError(ErrorInvalidRequest,
				"member %s reported partition %s that was never assigned to it", m.id, tp)
		}
	}
	return nil
}

func (c *Coordinator) applyReportedLocked(m *member, reported PartitionSet, requestEpoch int32, now time.Time) {
	for _, tp := range m.held.Sorted() {
		if reported.Contains(tp) {
			continue
		}
		// A partition granted after the member sent this request cannot yet
		// appear in its owned set. Do not interpret that as a release.
		if grantedAt, ok := m.heldSince[tp]; ok && grantedAt > requestEpoch {
			continue
		}
		delete(m.held, tp)
		delete(m.heldSince, tp)
		c.emitLocked(Event{
			Type:      EventPartitionReleased,
			Time:      now,
			MemberID:  m.id,
			Partition: tp,
		})
	}

	for _, tp := range reported.Sorted() {
		if m.held.Contains(tp) {
			continue
		}
		grantEpoch := requestEpoch
		if m.target.Contains(tp) {
			grantEpoch = m.epoch
		}
		m.held.Add(tp)
		m.heldSince[tp] = grantEpoch
	}
	m.reportedOwned = reported.Clone()
}

func (c *Coordinator) heartbeatResponseLocked(m *member, reported PartitionSet) HeartbeatResponse {
	pendingAssignment := m.target.Subtract(m.held)
	pendingRevocation := m.held.Subtract(m.target)
	added := make(PartitionSet)
	if reported != nil {
		added = m.held.Subtract(reported)
	}
	return HeartbeatResponse{
		GroupID:               c.groupID,
		MemberID:              m.id,
		MemberEpoch:           m.epoch,
		GroupEpoch:            c.groupEpoch,
		TargetAssignmentEpoch: c.targetAssignmentEpoch,
		State:                 c.memberStateLocked(m),
		Assignment:            m.held.Clone(),
		TargetAssignment:      m.target.Clone(),
		Added:                 added,
		Revoked:               pendingRevocation.Clone(),
		PendingAssignment:     pendingAssignment.Clone(),
		PendingRevocation:     pendingRevocation.Clone(),
		ErrorCode:             ErrorNone,
	}
}

// OffsetCommit stores offsets if and only if the member epoch is current and
// every partition is currently held by that member. Stale epochs are fenced.
func (c *Coordinator) OffsetCommit(request OffsetCommitRequest) (OffsetCommitResponse, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	now := c.clock()
	c.expireLocked(now, true)

	response := OffsetCommitResponse{
		ErrorCode:  ErrorNone,
		Partitions: make(map[TopicPartition]ErrorCode, len(request.Offsets)),
	}
	if err := c.checkGroupLocked(request.GroupID); err != nil {
		response.ErrorCode = errorCodeOf(err)
		for tp := range request.Offsets {
			response.Partitions[tp] = response.ErrorCode
		}
		return response, err
	}

	m, ok := c.members[request.MemberID]
	if !ok {
		err := protoError(ErrorUnknownMemberID, "unknown member %s", request.MemberID)
		response.ErrorCode = err.Code
		for tp := range request.Offsets {
			response.Partitions[tp] = err.Code
		}
		return response, err
	}
	if m.fenced || request.MemberEpoch != m.epoch {
		err := protoError(ErrorFencedMemberEpoch,
			"member %s commit epoch %d does not match current epoch %d",
			request.MemberID, request.MemberEpoch, m.epoch)
		response.ErrorCode = err.Code
		for tp := range request.Offsets {
			response.Partitions[tp] = err.Code
		}
		return response, err
	}

	for _, tp := range sortedOffsetKeys(request.Offsets) {
		if !m.held.Contains(tp) {
			response.Partitions[tp] = ErrorFencedMemberEpoch
		} else {
			response.Partitions[tp] = ErrorNone
		}
	}
	for _, code := range response.Partitions {
		if code != ErrorNone {
			for tp := range response.Partitions {
				response.Partitions[tp] = ErrorFencedMemberEpoch
			}
			err := protoError(ErrorFencedMemberEpoch,
				"member %s attempted to commit offsets for a partition it does not hold",
				request.MemberID)
			response.ErrorCode = ErrorFencedMemberEpoch
			return response, err
		}
	}
	for tp, offset := range request.Offsets {
		c.offsets[tp] = offset
	}
	return response, nil
}

// Leave removes a member voluntarily and releases all its partitions.
func (c *Coordinator) Leave(memberID string) error {
	c.mu.Lock()
	defer c.mu.Unlock()

	now := c.clock()
	c.expireLocked(now, true)
	return c.leaveLocked(memberID, now)
}

func (c *Coordinator) leaveLocked(memberID string, now time.Time) error {
	m, ok := c.members[memberID]
	if !ok {
		return protoError(ErrorUnknownMemberID, "unknown member %s", memberID)
	}
	if m.fenced {
		return nil
	}
	for _, tp := range m.held.Sorted() {
		c.emitLocked(Event{
			Type:      EventPartitionReleased,
			Time:      now,
			MemberID:  memberID,
			Partition: tp,
		})
	}
	c.fenceMemberLocked(m)
	if m.instanceID != "" && c.staticIndex[m.instanceID] == memberID {
		delete(c.staticIndex, m.instanceID)
	}
	c.emitLocked(Event{
		Type:       EventMemberLeft,
		Time:       now,
		MemberID:   memberID,
		InstanceID: m.instanceID,
	})
	c.advanceGroupEpochLocked()
	c.recomputeTargetLocked(now)
	c.reconcileLocked(now)
	return nil
}

// LeaveMember is the struct-request form of Leave.
func (c *Coordinator) LeaveMember(request LeaveRequest) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if err := c.checkGroupLocked(request.GroupID); err != nil {
		return err
	}
	return c.leaveLocked(request.MemberID, c.clock())
}

// Tick expires members whose session timeout has elapsed and reconciles
// blocked assignments. With no argument it uses the configured clock.
func (c *Coordinator) Tick(at ...time.Time) []Event {
	c.mu.Lock()
	defer c.mu.Unlock()

	now := c.clock()
	if len(at) > 0 {
		now = at[0]
	}
	before := len(c.events)
	c.expireLocked(now, true)
	c.reconcileLocked(now)
	return cloneEvents(c.events[before:])
}

// ExpireMembers is an explicit alias for Tick.
func (c *Coordinator) ExpireMembers(now ...time.Time) []Event {
	return c.Tick(now...)
}

// ExpireSessions is another explicit alias for Tick.
func (c *Coordinator) ExpireSessions(now ...time.Time) []Event {
	return c.Tick(now...)
}

// SetTopicPartitions updates partition metadata and triggers a new target
// assignment epoch when the group is active.
func (c *Coordinator) SetTopicPartitions(topic string, partitions int) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.setTopicPartitionsLocked(topic, partitions, c.clock())
}

// SetTopics updates several topic partition counts atomically.
func (c *Coordinator) SetTopics(topics map[string]int) error {
	c.mu.Lock()
	defer c.mu.Unlock()

	for topic, partitions := range topics {
		if topic == "" {
			return protoError(ErrorInvalidRequest, "topic name must not be empty")
		}
		if partitions < 0 {
			return protoError(ErrorInvalidRequest, "partition count must not be negative")
		}
		if partitions > maxPartitionCount {
			return protoError(ErrorInvalidRequest, "partition count is too large")
		}
	}
	now := c.clock()
	changed := false
	for topic, partitions := range topics {
		if c.topicPartitions[topic] != partitions {
			c.topicPartitions[topic] = partitions
			changed = true
		}
	}
	if changed && c.activeCountLocked() > 0 {
		c.advanceGroupEpochLocked()
		c.recomputeTargetLocked(now)
		c.reconcileLocked(now)
	}
	return nil
}

func (c *Coordinator) setTopicPartitionsLocked(topic string, partitions int, now time.Time) error {
	if topic == "" {
		return protoError(ErrorInvalidRequest, "topic name must not be empty")
	}
	if partitions < 0 {
		return protoError(ErrorInvalidRequest, "partition count must not be negative")
	}
	if partitions > maxPartitionCount {
		return protoError(ErrorInvalidRequest, "partition count is too large")
	}
	if c.topicPartitions[topic] == partitions {
		return nil
	}
	c.topicPartitions[topic] = partitions
	if c.activeCountLocked() > 0 {
		c.advanceGroupEpochLocked()
		c.recomputeTargetLocked(now)
		c.reconcileLocked(now)
	}
	return nil
}

// SetStrategy switches the assignor and immediately recomputes the target.
func (c *Coordinator) SetStrategy(strategy Strategy) error {
	assignor, err := NewAssignor(strategy)
	if err != nil {
		return err
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	c.assignor = assignor
	c.strategy = strategy
	if c.activeCountLocked() > 0 {
		now := c.clock()
		c.advanceGroupEpochLocked()
		c.recomputeTargetLocked(now)
		c.reconcileLocked(now)
	}
	return nil
}

// SetAssignor installs a custom assignor and recomputes the target.
func (c *Coordinator) SetAssignor(assignor Assignor) error {
	if assignor == nil {
		return protoError(ErrorInvalidRequest, "assignor must not be nil")
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	c.assignor = assignor
	if strategy := Strategy(assignor.Name()); strategy.Valid() {
		c.strategy = strategy
	}
	if c.activeCountLocked() > 0 {
		now := c.clock()
		c.advanceGroupEpochLocked()
		c.recomputeTargetLocked(now)
		c.reconcileLocked(now)
	}
	return nil
}

// GroupID returns the coordinator's group ID.
func (c *Coordinator) GroupID() string {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.groupID
}

// GroupEpoch returns the current group epoch.
func (c *Coordinator) GroupEpoch() int32 {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.groupEpoch
}

// TargetAssignmentEpoch returns the epoch of the latest target assignment.
func (c *Coordinator) TargetAssignmentEpoch() int32 {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.targetAssignmentEpoch
}

// Strategy returns the active strategy name.
func (c *Coordinator) Strategy() Strategy {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.strategy
}

// Member returns a snapshot of one member.
func (c *Coordinator) Member(memberID string) (MemberSnapshot, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	m, ok := c.members[memberID]
	if !ok {
		return MemberSnapshot{}, false
	}
	return c.memberSnapshotLocked(m), true
}

// Members returns snapshots of all members, including fenced tombstones, in
// member ID order.
func (c *Coordinator) Members() []MemberSnapshot {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.membersLocked(false)
}

// ActiveMembers returns snapshots of non-fenced members.
func (c *Coordinator) ActiveMembers() []MemberSnapshot {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.membersLocked(true)
}

// MemberCount returns the number of active members.
func (c *Coordinator) MemberCount() int {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.activeCountLocked()
}

// TargetAssignment returns one member's target assignment.
func (c *Coordinator) TargetAssignment(memberID string) PartitionSet {
	c.mu.Lock()
	defer c.mu.Unlock()
	m, ok := c.members[memberID]
	if !ok {
		return make(PartitionSet)
	}
	return m.target.Clone()
}

// CommittedOffset returns a committed offset.
func (c *Coordinator) CommittedOffset(tp TopicPartition) (int64, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	offset, ok := c.offsets[tp]
	return offset, ok
}

// CommittedOffsets returns a copy of all committed offsets.
func (c *Coordinator) CommittedOffsets() map[TopicPartition]int64 {
	c.mu.Lock()
	defer c.mu.Unlock()
	return cloneOffsets(c.offsets)
}

// TopicPartitions returns a copy of the coordinator's topic metadata.
func (c *Coordinator) TopicPartitions() map[string]int {
	c.mu.Lock()
	defer c.mu.Unlock()
	topics := make(map[string]int, len(c.topicPartitions))
	for topic, partitions := range c.topicPartitions {
		topics[topic] = partitions
	}
	return topics
}

// Snapshot returns a deep copy of the complete group state.
func (c *Coordinator) Snapshot() GroupSnapshot {
	c.mu.Lock()
	defer c.mu.Unlock()

	targets := make(map[string]PartitionSet, len(c.members))
	for _, m := range c.activeMembersLocked() {
		targets[m.id] = m.target.Clone()
	}
	topics := make(map[string]int, len(c.topicPartitions))
	for topic, partitions := range c.topicPartitions {
		topics[topic] = partitions
	}
	return GroupSnapshot{
		GroupID:               c.groupID,
		GroupEpoch:            c.groupEpoch,
		TargetAssignmentEpoch: c.targetAssignmentEpoch,
		Strategy:              c.strategy,
		Members:               c.membersLocked(false),
		TargetAssignment:      targets,
		CommittedOffsets:      cloneOffsets(c.offsets),
		TopicPartitions:       topics,
	}
}

// Events returns a copy of all events generated so far without draining them.
func (c *Coordinator) Events() []Event {
	c.mu.Lock()
	defer c.mu.Unlock()
	return cloneEvents(c.events)
}

// DrainEvents returns and clears all queued events.
func (c *Coordinator) DrainEvents() []Event {
	c.mu.Lock()
	defer c.mu.Unlock()
	events := cloneEvents(c.events)
	c.events = c.events[:0]
	return events
}

func (c *Coordinator) advanceGroupEpochLocked() {
	c.groupEpoch++
	c.targetAssignmentEpoch = c.groupEpoch
}

func (c *Coordinator) recomputeTargetLocked(now time.Time) {
	active := c.activeMembersLocked()
	if len(active) == 0 {
		return
	}

	infos := make([]MemberInfo, 0, len(active))
	subscribedTopics := make(map[string]struct{})
	for _, m := range active {
		infos = append(infos, MemberInfo{
			ID:           m.id,
			InstanceID:   m.instanceID,
			Subscription: append([]string(nil), m.subscription...),
			Current:      m.held.Clone(),
		})
		for _, topic := range m.subscription {
			subscribedTopics[topic] = struct{}{}
		}
	}

	partitions := make([]TopicPartition, 0)
	for topic := range subscribedTopics {
		count := c.topicPartitions[topic]
		for partition := 0; partition < count; partition++ {
			partitions = append(partitions, TopicPartition{Topic: topic, Partition: int32(partition)})
		}
	}
	SortPartitions(partitions)

	raw := c.assignor.Assign(infos, partitions)
	targets := normalizeAssignment(active, partitions, raw)
	for _, m := range active {
		m.target = targets[m.id]
		if m.establishedLocked() && m.epoch < c.targetAssignmentEpoch {
			// Existing members learn the new epoch in the next heartbeat.
			// Advancing it eagerly fences stale offset commits immediately.
			m.epoch = c.targetAssignmentEpoch
		}
	}
	c.emitLocked(Event{
		Type:                  EventTargetAssignmentUpdated,
		Time:                  now,
		GroupEpoch:            c.groupEpoch,
		TargetAssignmentEpoch: c.targetAssignmentEpoch,
		Partitions:            append([]TopicPartition(nil), partitions...),
	})
}

func (c *Coordinator) reconcileLocked(now time.Time) {
	changed := true
	for changed {
		changed = false
		for _, m := range c.activeMembersLocked() {
			if m.fenced || !m.eligible {
				continue
			}
			blocked := c.blockedPartitionsLocked(m)
			safe := m.target.Subtract(m.held).Subtract(blocked)
			if safe.Len() == 0 && blocked.Len() == 0 &&
				m.deliveredEpoch == c.targetAssignmentEpoch {
				m.blocked = false
				continue
			}
			if safe.Len() > 0 || (blocked.Len() == 0 && m.deliveredEpoch != c.targetAssignmentEpoch) {
				c.deliverTargetLocked(m, safe, now)
				changed = true
			}
			if m.blocked && blocked.Len() == 0 {
				c.emitLocked(Event{
					Type:        EventMemberWoken,
					Time:        now,
					MemberID:    m.id,
					MemberEpoch: m.epoch,
				})
			}
			m.blocked = blocked.Len() > 0
		}
	}
}

func (c *Coordinator) blockedPartitionsLocked(m *member) PartitionSet {
	blocked := make(PartitionSet)
	pending := m.target.Subtract(m.held)
	if pending.Len() == 0 {
		return blocked
	}
	others := c.activeMembersLocked()
	for _, tp := range pending.Sorted() {
		for _, other := range others {
			if other.id == m.id {
				continue
			}
			if other.held.Contains(tp) {
				blocked.Add(tp)
				break
			}
		}
	}
	return blocked
}

func (c *Coordinator) deliverTargetLocked(m *member, safe PartitionSet, now time.Time) {
	if m.epoch < c.targetAssignmentEpoch {
		m.epoch = c.targetAssignmentEpoch
	}
	for _, tp := range safe.Sorted() {
		m.held.Add(tp)
		m.heldSince[tp] = m.epoch
		c.emitLocked(Event{
			Type:        EventPartitionAssigned,
			Time:        now,
			MemberID:    m.id,
			MemberEpoch: m.epoch,
			Partition:   tp,
		})
	}
	if m.target.Subtract(m.held).Len() == 0 {
		m.deliveredEpoch = c.targetAssignmentEpoch
	}
}

func (c *Coordinator) syncRevocationEventsLocked(m *member) {
	pending := m.held.Subtract(m.target)
	newly := pending.Subtract(m.announcedRev)
	now := c.clock()
	for _, tp := range newly.Sorted() {
		c.emitLocked(Event{
			Type:        EventPartitionRevocation,
			Time:        now,
			MemberID:    m.id,
			MemberEpoch: m.epoch,
			Partition:   tp,
		})
	}
	m.announcedRev = pending.Clone()
}

func (c *Coordinator) memberStateLocked(m *member) MemberState {
	if m.fenced {
		return FENCED
	}
	pendingRevocation := m.held.Subtract(m.target)
	if pendingRevocation.Len() > 0 {
		return UNREVOKED_PARTITIONS
	}
	pendingAssignment := m.target.Subtract(m.held)
	if pendingAssignment.Len() > 0 {
		if c.blockedPartitionsLocked(m).Len() > 0 {
			return UNRELEASED_PARTITIONS
		}
		if m.deliveredEpoch != c.targetAssignmentEpoch {
			return ASSIGNING
		}
		return RECONCILING
	}
	if m.deliveredEpoch != c.targetAssignmentEpoch {
		return ASSIGNING
	}
	if m.held.Subtract(m.reportedOwned).Len() > 0 {
		return RECONCILING
	}
	return STABLE
}

func (c *Coordinator) expireLocked(now time.Time, reconcile bool) bool {
	expired := make([]*member, 0)
	for _, m := range c.memberPointersLocked() {
		if m.fenced || m.sessionTimeout <= 0 {
			continue
		}
		deadline := m.lastHeartbeat.Add(m.sessionTimeout)
		if !now.Before(deadline) {
			expired = append(expired, m)
		}
	}
	if len(expired) == 0 {
		return false
	}
	sort.Slice(expired, func(i, j int) bool {
		return expired[i].id < expired[j].id
	})
	for _, m := range expired {
		for _, tp := range m.held.Sorted() {
			c.emitLocked(Event{
				Type:      EventPartitionReleased,
				Time:      now,
				MemberID:  m.id,
				Partition: tp,
			})
		}
		c.fenceMemberLocked(m)
		if m.instanceID != "" && c.staticIndex[m.instanceID] == m.id {
			delete(c.staticIndex, m.instanceID)
		}
		c.emitLocked(Event{
			Type:       EventMemberEvicted,
			Time:       now,
			MemberID:   m.id,
			InstanceID: m.instanceID,
		})
		c.advanceGroupEpochLocked()
	}
	c.recomputeTargetLocked(now)
	if reconcile {
		c.reconcileLocked(now)
	}
	return true
}

func (c *Coordinator) fenceMemberLocked(m *member) {
	m.fenced = true
	m.held = make(PartitionSet)
	m.heldSince = make(map[TopicPartition]int32)
	m.target = make(PartitionSet)
	m.reportedOwned = make(PartitionSet)
	m.announcedRev = make(PartitionSet)
	m.eligible = false
	m.blocked = false
	m.deliveredEpoch = 0
	m.sessionTimeout = 0
}

func (c *Coordinator) checkGroupLocked(groupID string) error {
	if groupID != "" && groupID != c.groupID {
		return protoError(ErrorInvalidRequest,
			"group ID %s does not match coordinator group %s", groupID, c.groupID)
	}
	return nil
}

func (c *Coordinator) generateMemberIDLocked() string {
	for {
		c.nextMember++
		candidate := fmt.Sprintf("member-%d", c.nextMember)
		if _, exists := c.members[candidate]; !exists {
			return candidate
		}
	}
}

func (c *Coordinator) activeMembersLocked() []*member {
	active := make([]*member, 0, len(c.members))
	for _, m := range c.members {
		if !m.fenced {
			active = append(active, m)
		}
	}
	sort.Slice(active, func(i, j int) bool {
		return active[i].id < active[j].id
	})
	return active
}

func (c *Coordinator) memberPointersLocked() []*member {
	members := make([]*member, 0, len(c.members))
	for _, m := range c.members {
		members = append(members, m)
	}
	sort.Slice(members, func(i, j int) bool {
		return members[i].id < members[j].id
	})
	return members
}

func (c *Coordinator) activeCountLocked() int {
	count := 0
	for _, m := range c.members {
		if !m.fenced {
			count++
		}
	}
	return count
}

func (c *Coordinator) membersLocked(activeOnly bool) []MemberSnapshot {
	members := c.memberPointersLocked()
	snapshots := make([]MemberSnapshot, 0, len(members))
	for _, m := range members {
		if activeOnly && m.fenced {
			continue
		}
		snapshots = append(snapshots, c.memberSnapshotLocked(m))
	}
	return snapshots
}

func (c *Coordinator) memberSnapshotLocked(m *member) MemberSnapshot {
	return MemberSnapshot{
		MemberID:                    m.id,
		InstanceID:                  m.instanceID,
		State:                       c.memberStateLocked(m),
		MemberEpoch:                 m.epoch,
		Subscription:                append([]string(nil), m.subscription...),
		CurrentAssignment:           m.held.Clone(),
		TargetAssignment:            m.target.Clone(),
		PartitionsPendingRevocation: m.held.Subtract(m.target).Clone(),
		PartitionsPendingAssignment: m.target.Subtract(m.held).Clone(),
		LastHeartbeat:               m.lastHeartbeat,
		SessionTimeout:              m.sessionTimeout,
		Fenced:                      m.fenced,
	}
}

func (m *member) establishedLocked() bool {
	// A member that has never received a target assignment remains at epoch
	// zero while its first assignment is blocked by an old owner. Its epoch
	// advances atomically with the first safe delivery.
	return m.epoch > 0 || m.deliveredEpoch > 0
}

func (c *Coordinator) emitLocked(event Event) {
	if event.Time.IsZero() {
		event.Time = c.clock()
	}
	event.GroupID = c.groupID
	if event.GroupEpoch == 0 {
		event.GroupEpoch = c.groupEpoch
	}
	if event.TargetAssignmentEpoch == 0 {
		event.TargetAssignmentEpoch = c.targetAssignmentEpoch
	}
	c.events = append(c.events, event)
}

func normalizeAssignment(
	members []*member,
	partitions []TopicPartition,
	raw map[string]PartitionSet,
) map[string]PartitionSet {
	result := make(map[string]PartitionSet, len(members))
	byID := make(map[string]*member, len(members))
	expected := make(PartitionSet)
	for _, m := range members {
		result[m.id] = make(PartitionSet)
		byID[m.id] = m
		for _, tp := range partitions {
			if subscriptionContains(m.subscription, tp.Topic) {
				expected.Add(tp)
			}
		}
	}

	claimed := make(PartitionSet)
	memberIDs := make([]string, 0, len(members))
	for id := range byID {
		memberIDs = append(memberIDs, id)
	}
	sort.Strings(memberIDs)
	for _, id := range memberIDs {
		m := byID[id]
		for _, tp := range raw[id].Sorted() {
			if !expected.Contains(tp) || !subscriptionContains(m.subscription, tp.Topic) {
				continue
			}
			if claimed.Contains(tp) {
				continue
			}
			claimed.Add(tp)
			result[id].Add(tp)
		}
	}

	// Defensively repair an incomplete custom assignor. Missing partitions
	// go to the least loaded eligible member.
	for _, tp := range expected.Sorted() {
		if claimed.Contains(tp) {
			continue
		}
		bestID := ""
		bestLoad := 0
		for _, id := range memberIDs {
			m := byID[id]
			if !subscriptionContains(m.subscription, tp.Topic) {
				continue
			}
			load := result[id].Len()
			if bestID == "" || load < bestLoad || (load == bestLoad && id < bestID) {
				bestID = id
				bestLoad = load
			}
		}
		if bestID != "" {
			result[bestID].Add(tp)
			claimed.Add(tp)
		}
	}
	return result
}

func subscriptionContains(subscription []string, topic string) bool {
	for _, subscribed := range subscription {
		if subscribed == topic {
			return true
		}
	}
	return false
}

func equalStrings(left, right []string) bool {
	if len(left) != len(right) {
		return false
	}
	for i := range left {
		if left[i] != right[i] {
			return false
		}
	}
	return true
}

func cloneEpochMap(source map[TopicPartition]int32) map[TopicPartition]int32 {
	clone := make(map[TopicPartition]int32, len(source))
	for tp, epoch := range source {
		clone[tp] = epoch
	}
	return clone
}

func cloneOffsets(source map[TopicPartition]int64) map[TopicPartition]int64 {
	clone := make(map[TopicPartition]int64, len(source))
	for tp, offset := range source {
		clone[tp] = offset
	}
	return clone
}

func sortedOffsetKeys(offsets map[TopicPartition]int64) []TopicPartition {
	keys := make([]TopicPartition, 0, len(offsets))
	for tp := range offsets {
		keys = append(keys, tp)
	}
	SortPartitions(keys)
	return keys
}

func cloneEvents(events []Event) []Event {
	clone := make([]Event, len(events))
	for i, event := range events {
		clone[i] = event
		if event.Partitions != nil {
			clone[i].Partitions = append([]TopicPartition(nil), event.Partitions...)
		}
	}
	return clone
}

func errorCodeOf(err error) ErrorCode {
	if protocol, ok := err.(*ProtocolError); ok {
		return protocol.Code
	}
	return ErrorInvalidRequest
}
