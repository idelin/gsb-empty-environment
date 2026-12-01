package cooperative

import (
	"context"
	"errors"
	"reflect"
	"sort"
	"testing"
)

type protocolEvent struct {
	kind       string
	member     string
	partitions []Partition
}

func TestCooperativePlanNeverOffersUnownedMigrationInFirstRound(t *testing.T) {
	topics := []TopicSpec{{Name: "t", PartitionCount: 6}}
	members := []Member{
		{ID: "m1", Subscriptions: []string{"t"}, Owned: claimsFor("t", 3, 1)[:3]},
		{
			ID:            "m2",
			Subscriptions: []string{"t"},
			Owned: []Claim{
				{Partition: part("t", 3), Generation: 1},
				{Partition: part("t", 4), Generation: 1},
				{Partition: part("t", 5), Generation: 1},
			},
		},
		{ID: "m3", Subscriptions: []string{"t"}},
	}
	plan, err := PlanCooperativeRebalance(members, topics, Assignor{})
	if err != nil {
		t.Fatalf("PlanCooperativeRebalance: %v", err)
	}
	if len(plan.Target["m3"]) != 2 {
		t.Fatalf("m3 target = %v, want 2 partitions", plan.Target["m3"])
	}
	if len(plan.FirstRound["m3"]) != 0 {
		t.Fatalf("m3 first round = %v, want none", plan.FirstRound["m3"])
	}

	targetOwner := make(map[Partition]string)
	for memberID, partitions := range plan.Target {
		for _, partition := range partitions {
			if previous, exists := targetOwner[partition]; exists {
				t.Fatalf("target assigns %s to %s and %s", partition, previous, memberID)
			}
			targetOwner[partition] = memberID
		}
	}
	for memberID, partitions := range plan.FirstRound {
		for _, partition := range partitions {
			if targetOwner[partition] != memberID {
				t.Fatalf("first round gives %s to %s, target owner is %s",
					partition, memberID, targetOwner[partition])
			}
			if got := ownerOf(plan.Target, partition); got != memberID {
				t.Fatalf("internal target owner mismatch for %s", partition)
			}
		}
	}
	for memberID, revoked := range plan.Revocations {
		for _, partition := range revoked {
			if targetOwner[partition] == memberID {
				t.Fatalf("%s revokes target partition %s", memberID, partition)
			}
		}
	}
	for _, partition := range plan.Additions["m3"] {
		if owner := ownerOf(plan.FirstRound, partition); owner != "" {
			t.Fatalf("deferred partition %s is held by %s in first round", partition, owner)
		}
	}
}

func TestCoordinatorStrictTwoRoundAndZeroDoubleConsumption(t *testing.T) {
	topics := []TopicSpec{{Name: "t", PartitionCount: 6}}
	coordinator := NewCoordinator(topics, Assignor{})

	var events []protocolEvent
	var sessions []*MemberSession
	handle := func(session *MemberSession) (*MemberSession, error) {
		var err error
		err = session.SetCallbacks(MemberCallbacks{
			OnPartitionsRevoked: func(partitions []Partition) error {
				events = append(events, protocolEvent{
					kind:       "revoke",
					member:     session.ID(),
					partitions: copyPartitions(partitions),
				})
				return nil
			},
			OnSecondJoin: func() error {
				events = append(events, protocolEvent{kind: "second-join", member: session.ID()})
				return nil
			},
			OnPartitionsAssigned: func(partitions []Partition) error {
				events = append(events, protocolEvent{
					kind:       "assign",
					member:     session.ID(),
					partitions: copyPartitions(partitions),
				})
				return nil
			},
		})
		return session, err
	}

	m1, err := coordinator.Join(Member{
		ID:            "m1",
		Subscriptions: []string{"t"},
		Owned:         claimsFor("t", 3, 1),
	})
	if err != nil {
		t.Fatalf("join m1: %v", err)
	}
	if _, err := handle(m1); err != nil {
		t.Fatalf("callbacks m1: %v", err)
	}
	sessions = append(sessions, m1)

	m2, err := coordinator.Join(Member{
		ID:            "m2",
		Subscriptions: []string{"t"},
		Owned: []Claim{
			{Partition: part("t", 3), Generation: 1},
			{Partition: part("t", 4), Generation: 1},
			{Partition: part("t", 5), Generation: 1},
		},
	})
	if err != nil {
		t.Fatalf("join m2: %v", err)
	}
	if _, err := handle(m2); err != nil {
		t.Fatalf("callbacks m2: %v", err)
	}
	sessions = append(sessions, m2)

	m3, err := coordinator.Join(Member{ID: "m3", Subscriptions: []string{"t"}})
	if err != nil {
		t.Fatalf("join m3: %v", err)
	}
	if _, err := handle(m3); err != nil {
		t.Fatalf("callbacks m3: %v", err)
	}
	sessions = append(sessions, m3)

	result, err := coordinator.Rebalance(context.Background())
	if err != nil {
		t.Fatalf("Rebalance: %v", err)
	}
	if result.Rounds != 2 || !result.SecondJoin {
		t.Fatalf("rounds=%d secondJoin=%v, want 2,true", result.Rounds, result.SecondJoin)
	}
	if err := AuditConvergence(result.Final, coordinator.memberSnapshots(), topics); err != nil {
		t.Fatalf("final convergence audit: %v", err)
	}
	for _, session := range sessions {
		if session.State() != StateStable {
			t.Fatalf("%s state = %s, want stable", session.ID(), session.State())
		}
	}
	for memberID, count := range result.Final.Counts() {
		if count != 2 {
			t.Fatalf("%s final count = %d, want 2", memberID, count)
		}
	}
	if len(result.FirstRound["m3"]) != 0 {
		t.Fatalf("m3 received partitions in first round: %v", result.FirstRound["m3"])
	}

	lastRevoke := -1
	firstAssignment := len(events)
	for index, event := range events {
		if event.kind == "revoke" {
			lastRevoke = index
		}
		if event.kind == "assign" && index < firstAssignment {
			firstAssignment = index
		}
	}
	if firstAssignment < lastRevoke {
		t.Fatalf("assignment event occurred before the revocation barrier: %#v", events)
	}
	assignments := 0
	for _, event := range events {
		if event.kind == "assign" {
			assignments += len(event.partitions)
			if event.member == "m3" && event.partitions[0].Topic != "t" {
				t.Fatalf("unexpected m3 assignment: %v", event.partitions)
			}
		}
	}
	if assignments != 2 {
		t.Fatalf("round-two additions = %d, want 2", assignments)
	}
}

func TestOldGenerationZombieIsRevokedBeforeSecondRound(t *testing.T) {
	topics := []TopicSpec{{Name: "t", PartitionCount: 1}}
	coordinator := NewCoordinator(topics, Assignor{})
	var events []string

	current, err := coordinator.Join(
		Member{
			ID:            "current",
			Subscriptions: []string{"t"},
			Owned:         []Claim{{Partition: part("t", 0), Generation: 10}},
		},
		MemberCallbacks{
			OnPartitionsRevoked: func(partitions []Partition) error {
				events = append(events, "current-revoke")
				return nil
			},
			OnSecondJoin: func() error {
				events = append(events, "current-second-join")
				return nil
			},
			OnPartitionsAssigned: func(partitions []Partition) error {
				events = append(events, "current-assign")
				return nil
			},
		},
	)
	if err != nil {
		t.Fatalf("join current: %v", err)
	}
	zombie, err := coordinator.Join(
		Member{
			ID:            "zombie",
			Subscriptions: []string{"t"},
			Owned:         []Claim{{Partition: part("t", 0), Generation: 2}},
		},
		MemberCallbacks{
			OnPartitionsRevoked: func(partitions []Partition) error {
				events = append(events, "zombie-revoke")
				return nil
			},
			OnSecondJoin: func() error {
				events = append(events, "zombie-second-join")
				return nil
			},
			OnPartitionsAssigned: func(partitions []Partition) error {
				events = append(events, "zombie-assign")
				return nil
			},
		},
	)
	if err != nil {
		t.Fatalf("join zombie: %v", err)
	}

	result, err := coordinator.Rebalance(context.Background())
	if err != nil {
		t.Fatalf("Rebalance: %v", err)
	}
	if got := ownerOf(result.Final, part("t", 0)); got != "current" {
		t.Fatalf("final owner = %q, want current", got)
	}
	if len(zombie.Owned()) != 0 {
		t.Fatalf("zombie still owns %v", zombie.Owned())
	}
	if len(current.Owned()) != 1 {
		t.Fatalf("current owns %v, want exactly t-0", current.Owned())
	}
	if err := AuditConvergence(result.Final, coordinator.memberSnapshots(), topics); err != nil {
		t.Fatalf("convergence audit: %v", err)
	}

	revocationsDone := false
	for _, event := range events {
		switch event {
		case "zombie-revoke":
			revocationsDone = true
		case "zombie-second-join", "zombie-assign", "current-assign":
			if !revocationsDone {
				t.Fatalf("event %q happened before zombie revocation: %v", event, events)
			}
		}
	}
	if !containsString(events, "zombie-revoke") {
		t.Fatalf("old-generation claim was not revoked: %v", events)
	}
}

func TestCoordinatorConvergesAcrossTopologyChanges(t *testing.T) {
	topics := []TopicSpec{
		{Name: "a", PartitionCount: 6},
		{Name: "b", PartitionCount: 3},
	}
	coordinator := NewCoordinator(topics, Assignor{RackAware: true})
	auditor := Auditor{RackAware: true}

	var callbackAuditErr error
	auditCurrent := func(coordinator *Coordinator) {
		members := coordinator.memberSnapshots()
		if err := auditor.CheckClaims(members, topics); err != nil && callbackAuditErr == nil {
			callbackAuditErr = err
		}
	}
	join := func(member Member) *MemberSession {
		session, err := coordinator.Join(member, MemberCallbacks{
			OnPartitionsRevoked: func(partitions []Partition) error {
				auditCurrent(coordinator)
				return nil
			},
			OnSecondJoin: func() error {
				auditCurrent(coordinator)
				return nil
			},
			OnPartitionsAssigned: func(partitions []Partition) error {
				auditCurrent(coordinator)
				return nil
			},
		})
		if err != nil {
			t.Fatalf("join %s: %v", member.ID, err)
		}
		return session
	}

	alice := join(Member{
		ID:            "alice",
		Subscriptions: []string{"a", "b"},
		RackID:        "r1",
		Owned: append(
			claimsFor("a", 4, 1)[:2],
			claimsFor("b", 2, 1)[:2]...,
		),
	})
	bob := join(Member{
		ID:            "bob",
		Subscriptions: []string{"a", "b"},
		RackID:        "r2",
		Owned: append(
			claimsFor("a", 4, 1)[2:],
			claimsFor("b", 2, 1)[2:]...,
		),
	})
	_ = alice
	_ = bob

	assertRebalance := func(label string) {
		t.Helper()
		result, err := coordinator.Rebalance(context.Background())
		if err != nil {
			t.Fatalf("%s rebalance: %v", label, err)
		}
		if result.Rounds != 2 || !result.SecondJoin {
			t.Fatalf("%s did not complete two rounds", label)
		}
		members := coordinator.memberSnapshots()
		if err := auditor.CheckConvergence(result.Final, members, topics); err != nil {
			t.Fatalf("%s convergence: %v", label, err)
		}
		if callbackAuditErr != nil {
			t.Fatalf("%s callback phase audit: %v", label, callbackAuditErr)
		}
		for _, session := range members {
			if session.ID != "" && coordinator.sessions[session.ID].State() != StateStable {
				t.Fatalf("%s state for %s is not stable", label, session.ID)
			}
		}
	}

	assertRebalance("initial")

	carol := join(Member{ID: "carol", Subscriptions: []string{"a", "b"}, RackID: "r1"})
	_ = carol
	assertRebalance("expand")

	dave := join(Member{ID: "dave", Subscriptions: []string{"a"}, RackID: "r2"})
	_ = dave
	assertRebalance("heterogeneous-expand")

	if err := carol.SetSubscriptions([]string{"a"}); err != nil {
		t.Fatalf("subscription change: %v", err)
	}
	assertRebalance("subscription-change")

	if err := coordinator.Leave("bob"); err != nil {
		t.Fatalf("leave bob: %v", err)
	}
	assertRebalance("shrink")

	zombie := join(Member{
		ID:            "zombie",
		Subscriptions: []string{"a", "b"},
		RackID:        "r1",
		Owned: []Claim{
			{Partition: part("a", 0), Generation: 1},
			{Partition: part("b", 0), Generation: 1},
		},
	})
	_ = zombie
	assertRebalance("zombie-reconnect")
}

func TestAuditorDetectsDoubleOwnershipAndUnassignedPartitions(t *testing.T) {
	topics := []TopicSpec{{Name: "t", PartitionCount: 2}}
	members := []Member{
		{ID: "a", Subscriptions: []string{"t"}},
		{ID: "b", Subscriptions: []string{"t"}},
	}
	double := Assignment{
		"a": {part("t", 0), part("t", 1)},
		"b": {part("t", 0)},
	}
	err := AuditOwnership(double, members, topics)
	var invariant *InvariantError
	if !errors.As(err, &invariant) || invariant.Kind != "double-ownership" {
		t.Fatalf("double ownership audit = %v, want InvariantError(double-ownership)", err)
	}

	partial := Assignment{"a": {part("t", 0)}, "b": []Partition{}}
	err = AuditConvergence(partial, members, topics)
	if !errors.As(err, &invariant) || invariant.Kind != "unassigned-partition" {
		t.Fatalf("unassigned audit = %v, want InvariantError(unassigned-partition)", err)
	}
}

func containsString(values []string, want string) bool {
	for _, value := range values {
		if value == want {
			return true
		}
	}
	return false
}

func TestAssignmentsAreDeterministic(t *testing.T) {
	topics := []TopicSpec{{Name: "t", PartitionCount: 9}}
	members := []Member{
		{ID: "c", Subscriptions: []string{"t"}},
		{ID: "a", Subscriptions: []string{"t"}, Owned: claimsFor("t", 2, 1)},
		{ID: "b", Subscriptions: []string{"t"}},
	}
	first, err := Assign(members, topics)
	if err != nil {
		t.Fatalf("Assign: %v", err)
	}
	second, err := Assign(members, topics)
	if err != nil {
		t.Fatalf("Assign second: %v", err)
	}
	if !reflect.DeepEqual(first, second) {
		t.Fatalf("assignment changed between runs:\nfirst=%v\nsecond=%v", first, second)
	}
	for memberID, partitions := range first {
		if !sort.SliceIsSorted(partitions, func(i, j int) bool {
			return partitions[i].Less(partitions[j])
		}) {
			t.Fatalf("%s partitions are not sorted: %v", memberID, partitions)
		}
	}
}
