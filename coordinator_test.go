package kip848

import (
	"errors"
	"sync"
	"testing"
	"time"
)

type testClock struct {
	now time.Time
}

func newTestClock() *testClock {
	return &testClock{now: time.Date(2026, 11, 29, 10, 0, 0, 0, time.UTC)}
}

func (c *testClock) Now() time.Time {
	return c.now
}

func (c *testClock) Advance(duration time.Duration) {
	c.now = c.now.Add(duration)
}

func newHarness(t *testing.T, strategy Strategy, topics map[string]int) (*Coordinator, *testClock) {
	t.Helper()
	clock := newTestClock()
	coordinator := NewCoordinator(
		WithStrategy(strategy),
		WithTopics(topics),
		WithClock(clock.Now),
	)
	return coordinator, clock
}

func joinMember(t *testing.T, coordinator *Coordinator, request JoinRequest) JoinResponse {
	t.Helper()
	response, err := coordinator.Join(request)
	if err != nil {
		t.Fatalf("join %q: %v", request.MemberID, err)
	}
	return response
}

func heartbeat(t *testing.T, coordinator *Coordinator, request HeartbeatRequest) HeartbeatResponse {
	t.Helper()
	response, err := coordinator.Heartbeat(request)
	if err != nil {
		t.Fatalf("heartbeat %q epoch %d: %v", request.MemberID, request.MemberEpoch, err)
	}
	return response
}

func stabilizeMember(t *testing.T, coordinator *Coordinator, memberID string) MemberSnapshot {
	t.Helper()
	for attempt := 0; attempt < 6; attempt++ {
		snapshot, ok := coordinator.Member(memberID)
		if !ok {
			t.Fatalf("member %s not found", memberID)
		}
		if snapshot.State == STABLE {
			return snapshot
		}
		response := heartbeat(t, coordinator, HeartbeatRequest{
			MemberID:        memberID,
			MemberEpoch:     snapshot.MemberEpoch,
			OwnedPartitions: snapshot.CurrentAssignment.Subtract(snapshot.PartitionsPendingRevocation),
		})
		if response.State == STABLE {
			snapshot, _ = coordinator.Member(memberID)
			return snapshot
		}
	}
	snapshot, _ := coordinator.Member(memberID)
	t.Fatalf("member %s did not stabilize: state=%s epoch=%d held=%s target=%s pendingRev=%s",
		memberID, snapshot.State, snapshot.MemberEpoch, snapshot.CurrentAssignment,
		snapshot.TargetAssignment, snapshot.PartitionsPendingRevocation)
	return MemberSnapshot{}
}

func requireInvariant(t *testing.T, coordinator *Coordinator) {
	t.Helper()
	snapshot := coordinator.Snapshot()
	heldBy := make(map[TopicPartition]string)
	targetBy := make(map[TopicPartition]string)
	for _, member := range snapshot.Members {
		for _, tp := range member.CurrentAssignment.Sorted() {
			if previous, exists := heldBy[tp]; exists {
				t.Fatalf("partition %s is held by both %s and %s", tp, previous, member.MemberID)
			}
			heldBy[tp] = member.MemberID
		}
		for _, tp := range member.TargetAssignment.Sorted() {
			if previous, exists := targetBy[tp]; exists {
				t.Fatalf("partition %s is targeted by both %s and %s", tp, previous, member.MemberID)
			}
			targetBy[tp] = member.MemberID
		}
	}
}

func TestTwoPhaseCrossMemberHandoff(t *testing.T) {
	coordinator, _ := newHarness(t, Uniform, map[string]int{"orders": 2})

	joinedA := joinMember(t, coordinator, JoinRequest{
		MemberID: "A",
		Topics:   []string{"orders"},
	})
	if joinedA.State != ASSIGNING {
		t.Fatalf("new member state = %s, want ASSIGNING", joinedA.State)
	}
	firstA := heartbeat(t, coordinator, HeartbeatRequest{MemberID: "A"})
	if firstA.Assignment.Len() != 2 {
		t.Fatalf("first assignment = %s, want both partitions", firstA.Assignment)
	}
	if firstA.State != RECONCILING {
		t.Fatalf("first heartbeat state = %s, want RECONCILING", firstA.State)
	}
	stabilizeMember(t, coordinator, "A")
	requireInvariant(t, coordinator)

	joinMember(t, coordinator, JoinRequest{MemberID: "B", Topics: []string{"orders"}})
	snapshotA, _ := coordinator.Member("A")
	snapshotB, _ := coordinator.Member("B")
	if snapshotA.State != UNREVOKED_PARTITIONS {
		t.Fatalf("A state = %s, want UNREVOKED_PARTITIONS", snapshotA.State)
	}
	if snapshotB.State != UNRELEASED_PARTITIONS {
		t.Fatalf("B state = %s, want UNRELEASED_PARTITIONS", snapshotB.State)
	}
	if snapshotB.CurrentAssignment.Len() != 0 {
		t.Fatalf("B acquired %s before A revoked anything", snapshotB.CurrentAssignment)
	}
	moved := snapshotB.PartitionsPendingAssignment
	if moved.Len() != 1 {
		t.Fatalf("B pending assignment = %s, want one partition", moved)
	}
	partition := moved.Sorted()[0]
	if !snapshotA.PartitionsPendingRevocation.Contains(partition) {
		t.Fatalf("A pending revocation = %s, want %s", snapshotA.PartitionsPendingRevocation, partition)
	}

	// B heartbeats while blocked: it must not acquire the partition.
	blockedB := heartbeat(t, coordinator, HeartbeatRequest{MemberID: "B"})
	if blockedB.Assignment.Len() != 0 {
		t.Fatalf("blocked B received assignment %s", blockedB.Assignment)
	}
	if blockedB.State != UNRELEASED_PARTITIONS {
		t.Fatalf("blocked B state = %s", blockedB.State)
	}
	requireInvariant(t, coordinator)

	// A's first heartbeat after the new target still reports the old owner
	// set. The coordinator must only instruct revocation.
	revokeA := heartbeat(t, coordinator, HeartbeatRequest{
		MemberID:        "A",
		MemberEpoch:     snapshotA.MemberEpoch - 1,
		OwnedPartitions: snapshotA.CurrentAssignment,
	})
	if !revokeA.Revoked.Contains(partition) {
		t.Fatalf("A revocation instruction = %s, want %s", revokeA.Revoked, partition)
	}
	snapshotB, _ = coordinator.Member("B")
	if snapshotB.CurrentAssignment.Len() != 0 {
		t.Fatalf("B acquired %s in the same heartbeat that instructed A to revoke", snapshotB.CurrentAssignment)
	}
	requireInvariant(t, coordinator)

	// A now reports that the partition is gone. Only now may B acquire it.
	stillHeldA := snapshotA.CurrentAssignment.Subtract(NewPartitionSet(partition))
	releasedA := heartbeat(t, coordinator, HeartbeatRequest{
		MemberID:        "A",
		MemberEpoch:     snapshotA.MemberEpoch,
		OwnedPartitions: stillHeldA,
	})
	if releasedA.Assignment.Contains(partition) {
		t.Fatalf("A still thinks it owns %s", partition)
	}
	snapshotB, _ = coordinator.Member("B")
	if !snapshotB.CurrentAssignment.Contains(partition) {
		t.Fatalf("B did not receive %s after A revocation: %s", partition, snapshotB.CurrentAssignment)
	}
	if snapshotB.MemberEpoch != coordinator.TargetAssignmentEpoch() {
		t.Fatalf("B epoch = %d, want target epoch %d",
			snapshotB.MemberEpoch, coordinator.TargetAssignmentEpoch())
	}
	if snapshotB.State != RECONCILING {
		t.Fatalf("B state after safe delivery = %s, want RECONCILING", snapshotB.State)
	}
	requireInvariant(t, coordinator)

	catchUpB := heartbeat(t, coordinator, HeartbeatRequest{
		MemberID:        "B",
		MemberEpoch:     0,
		OwnedPartitions: NewPartitionSet(),
	})
	if !catchUpB.Added.Contains(partition) || catchUpB.MemberEpoch != snapshotB.MemberEpoch {
		t.Fatalf("B catch-up response = epoch %d added %s", catchUpB.MemberEpoch, catchUpB.Added)
	}
	confirmedB := heartbeat(t, coordinator, HeartbeatRequest{
		MemberID:        "B",
		MemberEpoch:     catchUpB.MemberEpoch,
		OwnedPartitions: catchUpB.Assignment,
	})
	if confirmedB.State != STABLE {
		t.Fatalf("B state after confirmation = %s, want STABLE", confirmedB.State)
	}
	snapshotA, _ = coordinator.Member("A")
	if snapshotA.State != STABLE {
		t.Fatalf("A state after revocation = %s, want STABLE", snapshotA.State)
	}
	requireInvariant(t, coordinator)
}

func TestTimeoutDuringRevocationReleasesToTarget(t *testing.T) {
	coordinator, clock := newHarness(t, Uniform, map[string]int{"events": 2})

	joinMember(t, coordinator, JoinRequest{
		MemberID:       "A",
		Topics:         []string{"events"},
		SessionTimeout: 10 * time.Second,
	})
	stabilizeMember(t, coordinator, "A")

	joinMember(t, coordinator, JoinRequest{
		MemberID:       "B",
		Topics:         []string{"events"},
		SessionTimeout: time.Hour,
	})
	blocked := heartbeat(t, coordinator, HeartbeatRequest{MemberID: "B"})
	if blocked.Assignment.Len() != 0 {
		t.Fatalf("B received assignment while A still held everything: %s", blocked.Assignment)
	}
	snapshotA, _ := coordinator.Member("A")
	snapshotB, _ := coordinator.Member("B")
	moved := snapshotB.PartitionsPendingAssignment.Sorted()[0]
	if !snapshotA.PartitionsPendingRevocation.Contains(moved) {
		t.Fatalf("A is not pending revocation of %s", moved)
	}

	clock.Advance(11 * time.Second)
	events := coordinator.Tick(clock.Now())
	if len(events) == 0 {
		t.Fatal("timeout produced no events")
	}

	snapshotA, _ = coordinator.Member("A")
	if !snapshotA.Fenced || snapshotA.State != FENCED {
		t.Fatalf("A after timeout: fenced=%v state=%s", snapshotA.Fenced, snapshotA.State)
	}
	if snapshotA.CurrentAssignment.Len() != 0 {
		t.Fatalf("fenced A still holds %s", snapshotA.CurrentAssignment)
	}
	snapshotB, _ = coordinator.Member("B")
	if !snapshotB.CurrentAssignment.Contains(moved) {
		t.Fatalf("B did not receive %s after A timeout: %s", moved, snapshotB.CurrentAssignment)
	}
	requireInvariant(t, coordinator)

	if _, err := coordinator.Heartbeat(HeartbeatRequest{MemberID: "A", MemberEpoch: 1}); err == nil {
		t.Fatal("fenced A heartbeat unexpectedly succeeded")
	}
	response, err := coordinator.OffsetCommit(OffsetCommitRequest{
		MemberID:    "A",
		MemberEpoch: 1,
		Offsets:     map[TopicPartition]int64{{Topic: "events", Partition: 0}: 7},
	})
	if err == nil || response.ErrorCode != FENCED_MEMBER_EPOCH {
		t.Fatalf("fenced A commit = code %s err %v", response.ErrorCode, err)
	}
}

func TestOffsetCommitFencesStaleEpochAndUnownedPartition(t *testing.T) {
	coordinator, _ := newHarness(t, Uniform, map[string]int{"payments": 4})

	joinMember(t, coordinator, JoinRequest{MemberID: "A", Topics: []string{"payments"}})
	stabilizeMember(t, coordinator, "A")
	beforeJoin, _ := coordinator.Member("A")

	joinMember(t, coordinator, JoinRequest{MemberID: "B", Topics: []string{"payments"}})
	afterJoin, _ := coordinator.Member("A")
	if afterJoin.MemberEpoch <= beforeJoin.MemberEpoch {
		t.Fatalf("A epoch did not advance: before=%d after=%d",
			beforeJoin.MemberEpoch, afterJoin.MemberEpoch)
	}

	// Old epoch, even for a currently held partition, is fenced.
	stalePartition := afterJoin.CurrentAssignment.Sorted()[0]
	response, err := coordinator.OffsetCommit(OffsetCommitRequest{
		MemberID:    "A",
		MemberEpoch: beforeJoin.MemberEpoch,
		Offsets:     map[TopicPartition]int64{stalePartition: 41},
	})
	if err == nil || response.ErrorCode != FENCED_MEMBER_EPOCH {
		t.Fatalf("stale commit = code %s err %v", response.ErrorCode, err)
	}
	if _, committed := coordinator.CommittedOffset(stalePartition); committed {
		t.Fatal("stale commit modified the committed offset")
	}

	// Current epoch and currently held partition succeeds.
	held := afterJoin.TargetAssignment.Sorted()[0]
	response, err = coordinator.OffsetCommit(OffsetCommitRequest{
		MemberID:    "A",
		MemberEpoch: afterJoin.MemberEpoch,
		Offsets:     map[TopicPartition]int64{held: 42},
	})
	if err != nil || response.ErrorCode != ErrorNone {
		t.Fatalf("valid commit = code %s err %v", response.ErrorCode, err)
	}
	if offset, _ := coordinator.CommittedOffset(held); offset != 42 {
		t.Fatalf("committed offset = %d, want 42", offset)
	}

	// A revokes the partition that moved to B, then both members converge.
	// Once A no longer holds it, a commit for that partition is fenced even
	// at A's current epoch.
	snapshotA, _ := coordinator.Member("A")
	heartbeat(t, coordinator, HeartbeatRequest{
		MemberID:        "A",
		MemberEpoch:     snapshotA.MemberEpoch,
		OwnedPartitions: snapshotA.TargetAssignment,
	})
	snapshotB, _ := coordinator.Member("B")
	unowned := snapshotB.TargetAssignment.Sorted()[0]
	response, err = coordinator.OffsetCommit(OffsetCommitRequest{
		MemberID:    "A",
		MemberEpoch: snapshotA.MemberEpoch,
		Offsets:     map[TopicPartition]int64{unowned: 99},
	})
	if err == nil || response.ErrorCode != FENCED_MEMBER_EPOCH {
		t.Fatalf("unowned commit = code %s err %v", response.ErrorCode, err)
	}
	if _, committed := coordinator.CommittedOffset(unowned); committed {
		t.Fatal("unowned commit modified the committed offset")
	}
}

func TestStaticInstanceTakeoverKeepsAssignment(t *testing.T) {
	coordinator, _ := newHarness(t, Uniform, map[string]int{"audit": 5})

	joinedA := joinMember(t, coordinator, JoinRequest{
		MemberID:   "A",
		InstanceID: "instance-1",
		Topics:     []string{"audit"},
	})
	stabilizedA := stabilizeMember(t, coordinator, "A")
	epochBefore := coordinator.GroupEpoch()
	targetEpochBefore := coordinator.TargetAssignmentEpoch()
	coordinator.DrainEvents()

	joinedB := joinMember(t, coordinator, JoinRequest{
		MemberID:   "B",
		InstanceID: "instance-1",
		Topics:     []string{"audit"},
	})
	if joinedB.MemberEpoch != stabilizedA.MemberEpoch {
		t.Fatalf("replacement epoch = %d, want inherited %d",
			joinedB.MemberEpoch, stabilizedA.MemberEpoch)
	}
	if coordinator.GroupEpoch() != epochBefore || coordinator.TargetAssignmentEpoch() != targetEpochBefore {
		t.Fatalf("static takeover changed epochs: group %d->%d target %d->%d",
			epochBefore, coordinator.GroupEpoch(), targetEpochBefore, coordinator.TargetAssignmentEpoch())
	}

	fencedA, _ := coordinator.Member("A")
	if !fencedA.Fenced || fencedA.State != FENCED {
		t.Fatalf("old incarnation state = %s fenced=%v", fencedA.State, fencedA.Fenced)
	}
	replacementB, _ := coordinator.Member("B")
	if !replacementB.CurrentAssignment.Equal(stabilizedA.CurrentAssignment) {
		t.Fatalf("replacement assignment = %s, want %s",
			replacementB.CurrentAssignment, stabilizedA.CurrentAssignment)
	}
	if !replacementB.TargetAssignment.Equal(stabilizedA.TargetAssignment) {
		t.Fatalf("replacement target = %s, want %s",
			replacementB.TargetAssignment, stabilizedA.TargetAssignment)
	}
	if replacementB.State != STABLE {
		t.Fatalf("replacement state = %s, want STABLE", replacementB.State)
	}
	for _, event := range coordinator.DrainEvents() {
		if event.Type == EventPartitionAssigned || event.Type == EventPartitionReleased {
			t.Fatalf("static takeover migrated partition %s via %s", event.Partition, event.Type)
		}
	}

	if _, err := coordinator.OffsetCommit(OffsetCommitRequest{
		MemberID:    "A",
		MemberEpoch: joinedA.MemberEpoch,
		Offsets:     map[TopicPartition]int64{{Topic: "audit", Partition: 0}: 5},
	}); err == nil {
		t.Fatal("fenced old incarnation committed offsets")
	}
	valid := replacementB.CurrentAssignment.Sorted()[0]
	response, err := coordinator.OffsetCommit(OffsetCommitRequest{
		MemberID:    "B",
		MemberEpoch: replacementB.MemberEpoch,
		Offsets:     map[TopicPartition]int64{valid: 77},
	})
	if err != nil || response.ErrorCode != ErrorNone {
		t.Fatalf("replacement commit = %s err %v", response.ErrorCode, err)
	}
	requireInvariant(t, coordinator)
}

func TestStaticTakeoverDuringRevocationPreservesPendingState(t *testing.T) {
	coordinator, _ := newHarness(t, Uniform, map[string]int{"archive": 4})
	joinMember(t, coordinator, JoinRequest{
		MemberID:   "A",
		InstanceID: "instance-7",
		Topics:     []string{"archive"},
	})
	stabilizeMember(t, coordinator, "A")
	joinMember(t, coordinator, JoinRequest{MemberID: "B", Topics: []string{"archive"}})
	heartbeat(t, coordinator, HeartbeatRequest{MemberID: "B"})
	before, _ := coordinator.Member("A")
	if before.State != UNREVOKED_PARTITIONS {
		t.Fatalf("A state = %s, want UNREVOKED_PARTITIONS", before.State)
	}
	epochBefore := coordinator.GroupEpoch()
	targetEpochBefore := coordinator.TargetAssignmentEpoch()
	coordinator.DrainEvents()

	joinMember(t, coordinator, JoinRequest{
		MemberID:   "A2",
		InstanceID: "instance-7",
		// Topics intentionally omitted: a static replacement inherits the
		// existing subscription.
	})
	replacement, _ := coordinator.Member("A2")
	if !replacement.CurrentAssignment.Equal(before.CurrentAssignment) ||
		!replacement.TargetAssignment.Equal(before.TargetAssignment) ||
		!replacement.PartitionsPendingRevocation.Equal(before.PartitionsPendingRevocation) {
		t.Fatalf("replacement state = held %s target %s pending %s, want inherited %s / %s / %s",
			replacement.CurrentAssignment, replacement.TargetAssignment,
			replacement.PartitionsPendingRevocation, before.CurrentAssignment,
			before.TargetAssignment, before.PartitionsPendingRevocation)
	}
	if replacement.State != UNREVOKED_PARTITIONS {
		t.Fatalf("replacement state = %s, want UNREVOKED_PARTITIONS", replacement.State)
	}
	if coordinator.GroupEpoch() != epochBefore || coordinator.TargetAssignmentEpoch() != targetEpochBefore {
		t.Fatal("static takeover during revocation advanced group epochs")
	}
	for _, event := range coordinator.DrainEvents() {
		if event.Type == EventPartitionAssigned || event.Type == EventPartitionReleased {
			t.Fatalf("static takeover migrated %s via %s", event.Partition, event.Type)
		}
	}

	revoked := heartbeat(t, coordinator, HeartbeatRequest{
		MemberID:        "A2",
		MemberEpoch:     replacement.MemberEpoch,
		OwnedPartitions: replacement.CurrentAssignment.Subtract(replacement.PartitionsPendingRevocation),
	})
	if revoked.State != STABLE {
		t.Fatalf("replacement state after revocation = %s, want STABLE", revoked.State)
	}
	stabilizeMember(t, coordinator, "B")
	stabilizeMember(t, coordinator, "A2")
	requireInvariant(t, coordinator)
}

func TestConsecutiveMembershipChangesRecomputeTargetWithoutDeadlock(t *testing.T) {
	coordinator, _ := newHarness(t, Uniform, map[string]int{"ledger": 6})

	joinMember(t, coordinator, JoinRequest{MemberID: "A", Topics: []string{"ledger"}})
	stabilizeMember(t, coordinator, "A")

	joinMember(t, coordinator, JoinRequest{MemberID: "B", Topics: []string{"ledger"}})
	blockedB := heartbeat(t, coordinator, HeartbeatRequest{MemberID: "B"})
	if blockedB.Assignment.Len() != 0 {
		t.Fatalf("B should be blocked by A, got %s", blockedB.Assignment)
	}
	targetAfterB, _ := coordinator.Member("B")

	// C joins before A has revoked anything. The old target assignment must
	// be overwritten rather than queued behind the first rebalance.
	joinMember(t, coordinator, JoinRequest{MemberID: "C", Topics: []string{"ledger"}})
	blockedC := heartbeat(t, coordinator, HeartbeatRequest{MemberID: "C"})
	if blockedC.Assignment.Len() != 0 {
		t.Fatalf("C should be blocked by A, got %s", blockedC.Assignment)
	}
	targetAfterC, _ := coordinator.Member("B")
	targetCountAfterC := 0
	for _, member := range coordinator.ActiveMembers() {
		targetCountAfterC += member.TargetAssignment.Len()
	}
	if targetCountAfterC != 6 {
		t.Fatalf("target after C covers %d partitions, want 6", targetCountAfterC)
	}
	if targetAfterC.TargetAssignment.Equal(targetAfterB.TargetAssignment) && len(targetAfterB.TargetAssignment) == 3 {
		t.Fatalf("B target was not recomputed on the second membership change: %s",
			targetAfterC.TargetAssignment)
	}

	// A reports exactly its current target, revoking everything else. This
	// releases all blockers in one heartbeat.
	snapshotA, _ := coordinator.Member("A")
	released := heartbeat(t, coordinator, HeartbeatRequest{
		MemberID:        "A",
		MemberEpoch:     snapshotA.MemberEpoch,
		OwnedPartitions: snapshotA.TargetAssignment,
	})
	if released.State != STABLE {
		t.Fatalf("A after releasing revoked partitions = %s, want STABLE", released.State)
	}

	// Both blocked members are woken without needing another membership
	// change. They consume the assignment and converge.
	stabilizeMember(t, coordinator, "B")
	stabilizeMember(t, coordinator, "C")
	stabilizeMember(t, coordinator, "A")

	snapshot := coordinator.Snapshot()
	if snapshot.GroupEpoch != snapshot.TargetAssignmentEpoch {
		t.Fatalf("group epoch %d != target epoch %d",
			snapshot.GroupEpoch, snapshot.TargetAssignmentEpoch)
	}
	assigned := make(map[TopicPartition]string)
	for _, member := range snapshot.Members {
		if member.Fenced {
			continue
		}
		if member.State != STABLE {
			t.Fatalf("member %s did not converge: %s", member.MemberID, member.State)
		}
		for _, tp := range member.CurrentAssignment.Sorted() {
			if previous, exists := assigned[tp]; exists {
				t.Fatalf("partition %s held by %s and %s", tp, previous, member.MemberID)
			}
			assigned[tp] = member.MemberID
		}
	}
	if len(assigned) != 6 {
		t.Fatalf("converged assignment covers %d partitions, want 6", len(assigned))
	}
	for _, member := range snapshot.Members {
		if !member.Fenced && member.CurrentAssignment.Len() != 2 {
			t.Fatalf("member %s has %d partitions, want 2",
				member.MemberID, member.CurrentAssignment.Len())
		}
	}
	requireInvariant(t, coordinator)
}

func TestSafeTargetPartitionsDeliveredWhileAnotherIsBlocked(t *testing.T) {
	coordinator, _ := newHarness(t, Uniform, map[string]int{"timeline": 4})
	joinMember(t, coordinator, JoinRequest{MemberID: "A", Topics: []string{"timeline"}})
	stabilizeMember(t, coordinator, "A")
	joinMember(t, coordinator, JoinRequest{MemberID: "B", Topics: []string{"timeline"}})
	heartbeat(t, coordinator, HeartbeatRequest{MemberID: "B"})

	// Two new partitions are free. B's target now contains them plus one
	// partition that is still held by A. The free partitions must be
	// delivered incrementally rather than waiting for A's revocation.
	if err := coordinator.SetTopicPartitions("timeline", 6); err != nil {
		t.Fatalf("set partitions: %v", err)
	}
	snapshotB, _ := coordinator.Member("B")
	if snapshotB.CurrentAssignment.Len() != 2 {
		t.Fatalf("B current = %s, want two newly free partitions", snapshotB.CurrentAssignment)
	}
	if snapshotB.PartitionsPendingAssignment.Len() != 1 {
		t.Fatalf("B pending assignment = %s, want one blocked partition",
			snapshotB.PartitionsPendingAssignment)
	}
	if snapshotB.State != UNRELEASED_PARTITIONS {
		t.Fatalf("B state = %s, want UNRELEASED_PARTITIONS", snapshotB.State)
	}
	blocked := snapshotB.PartitionsPendingAssignment.Sorted()[0]
	snapshotA, _ := coordinator.Member("A")
	if !snapshotA.CurrentAssignment.Contains(blocked) {
		t.Fatalf("blocked partition %s is not held by A", blocked)
	}
	requireInvariant(t, coordinator)

	heartbeat(t, coordinator, HeartbeatRequest{
		MemberID:        "A",
		MemberEpoch:     snapshotA.MemberEpoch,
		OwnedPartitions: snapshotA.CurrentAssignment.Subtract(snapshotA.PartitionsPendingRevocation),
	})
	snapshotB, _ = coordinator.Member("B")
	if !snapshotB.CurrentAssignment.Contains(blocked) {
		t.Fatalf("B did not receive %s after A revoked it: %s", blocked, snapshotB.CurrentAssignment)
	}
	stabilizeMember(t, coordinator, "B")
	stabilizeMember(t, coordinator, "A")
	requireInvariant(t, coordinator)
}

func TestLeaveReleasesPartitionsAndRejectsOldCommit(t *testing.T) {
	coordinator, _ := newHarness(t, Uniform, map[string]int{"jobs": 2})
	joinMember(t, coordinator, JoinRequest{MemberID: "A", Topics: []string{"jobs"}})
	stabilizeMember(t, coordinator, "A")
	joinMember(t, coordinator, JoinRequest{MemberID: "B", Topics: []string{"jobs"}})
	snapshotA, _ := coordinator.Member("A")

	if err := coordinator.Leave("A"); err != nil {
		t.Fatalf("leave: %v", err)
	}
	fenced, _ := coordinator.Member("A")
	if fenced.State != FENCED || fenced.CurrentAssignment.Len() != 0 {
		t.Fatalf("left member = state %s held %s", fenced.State, fenced.CurrentAssignment)
	}
	stabilizeMember(t, coordinator, "B")
	snapshotB, _ := coordinator.Member("B")
	if snapshotB.CurrentAssignment.Len() != 2 {
		t.Fatalf("B holds %s, want both partitions", snapshotB.CurrentAssignment)
	}
	response, err := coordinator.OffsetCommit(OffsetCommitRequest{
		MemberID:    "A",
		MemberEpoch: snapshotA.MemberEpoch,
		Offsets:     map[TopicPartition]int64{{Topic: "jobs", Partition: 0}: 1},
	})
	if err == nil || response.ErrorCode != FENCED_MEMBER_EPOCH {
		t.Fatalf("left member commit = %s err %v", response.ErrorCode, err)
	}
}

func TestTopicPartitionUpdateRevokesRemovedPartition(t *testing.T) {
	coordinator, _ := newHarness(t, Uniform, map[string]int{"metrics": 3})
	joinMember(t, coordinator, JoinRequest{MemberID: "A", Topics: []string{"metrics"}})
	stabilizeMember(t, coordinator, "A")

	if err := coordinator.SetTopicPartitions("metrics", 2); err != nil {
		t.Fatalf("set topic partitions: %v", err)
	}
	snapshot, _ := coordinator.Member("A")
	if !snapshot.PartitionsPendingRevocation.Equal(NewPartitionSet(TP("metrics", 2))) {
		t.Fatalf("pending revocation = %s, want metrics-2", snapshot.PartitionsPendingRevocation)
	}
	if snapshot.State != UNREVOKED_PARTITIONS {
		t.Fatalf("state = %s, want UNREVOKED_PARTITIONS", snapshot.State)
	}
	response := heartbeat(t, coordinator, HeartbeatRequest{
		MemberID:        "A",
		MemberEpoch:     snapshot.MemberEpoch,
		OwnedPartitions: snapshot.CurrentAssignment.Subtract(snapshot.PartitionsPendingRevocation),
	})
	if response.State != STABLE {
		t.Fatalf("state after revocation = %s, want STABLE", response.State)
	}
	if response.Assignment.Contains(TP("metrics", 2)) {
		t.Fatal("removed partition is still assigned")
	}
}

func TestProtocolErrorsExposeCodes(t *testing.T) {
	coordinator, _ := newHarness(t, Uniform, map[string]int{"t": 1})
	_, err := coordinator.Heartbeat(HeartbeatRequest{MemberID: "missing"})
	if !errors.Is(err, &ProtocolError{Code: UNKNOWN_MEMBER_ID}) {
		t.Fatalf("error %v does not match UNKNOWN_MEMBER_ID", err)
	}
	_, err = coordinator.OffsetCommit(OffsetCommitRequest{
		MemberID:    "missing",
		MemberEpoch: 1,
		Offsets:     map[TopicPartition]int64{TP("t", 0): 1},
	})
	if !errors.Is(err, &ProtocolError{Code: UNKNOWN_MEMBER_ID}) {
		t.Fatalf("error %v does not match UNKNOWN_MEMBER_ID", err)
	}
}

func TestConcurrentCoordinatorAccess(t *testing.T) {
	coordinator, _ := newHarness(t, Uniform, map[string]int{"parallel": 4})
	joinMember(t, coordinator, JoinRequest{MemberID: "A", Topics: []string{"parallel"}})
	stabilizeMember(t, coordinator, "A")

	var wait sync.WaitGroup
	for worker := 0; worker < 8; worker++ {
		wait.Add(1)
		go func(worker int) {
			defer wait.Done()
			for iteration := 0; iteration < 100; iteration++ {
				if worker%2 == 0 {
					snapshot, ok := coordinator.Member("A")
					if !ok {
						t.Errorf("member disappeared")
						return
					}
					_, _ = coordinator.Heartbeat(HeartbeatRequest{
						MemberID:        "A",
						MemberEpoch:     snapshot.MemberEpoch,
						OwnedPartitions: snapshot.CurrentAssignment,
					})
					continue
				}
				_ = coordinator.Snapshot()
				_ = coordinator.Events()
				_ = coordinator.MemberCount()
			}
		}(worker)
	}
	wait.Wait()
	requireInvariant(t, coordinator)
}
