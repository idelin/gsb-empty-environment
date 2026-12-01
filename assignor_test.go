package cooperative

import (
	"errors"
	"reflect"
	"testing"
)

func part(topic string, index int) Partition {
	return Partition{Topic: topic, Index: index}
}

func claimsFor(topic string, count int, generation int64) []Claim {
	claims := make([]Claim, 0, count)
	for index := 0; index < count; index++ {
		claims = append(claims, Claim{
			Partition:  part(topic, index),
			Generation: generation,
		})
	}
	return claims
}

func ownerOf(assignment Assignment, partition Partition) string {
	for memberID, partitions := range assignment {
		for _, candidate := range partitions {
			if candidate == partition {
				return memberID
			}
		}
	}
	return ""
}

func TestConstrainedStickyHeterogeneousSubscriptions(t *testing.T) {
	topics := []TopicSpec{
		{Name: "alpha", PartitionCount: 3},
		{Name: "beta", PartitionCount: 3},
	}
	members := []Member{
		{
			ID:            "alice",
			Subscriptions: []string{"alpha"},
			Owned:         claimsFor("alpha", 3, 1),
		},
		{
			ID:            "bob",
			Subscriptions: []string{"beta"},
			Owned:         claimsFor("beta", 3, 1),
		},
		{
			ID:            "carol",
			Subscriptions: []string{"alpha", "beta"},
		},
	}

	result, err := (Assignor{}).Evaluate(members, topics)
	if err != nil {
		t.Fatalf("Evaluate: %v", err)
	}
	if result.Migrations != 2 {
		t.Fatalf("migrations = %d, want 2", result.Migrations)
	}
	for memberID, count := range result.Counts {
		if count != 2 {
			t.Fatalf("member %s has %d partitions, want 2", memberID, count)
		}
	}
	if ownerOf(result.Assignment, part("alpha", 0)) != "alice" {
		t.Fatalf("alice lost alpha-0 despite no need to move it")
	}
	if ownerOf(result.Assignment, part("beta", 0)) != "bob" {
		t.Fatalf("bob lost beta-0 despite no need to move it")
	}
	if ok, err := CheckBalance(result.Assignment, members, topics); err != nil || !ok {
		t.Fatalf("CheckBalance = %v, %v; want true, nil", ok, err)
	}
}

func TestPairwiseBalanceAllowsUntransferableSkewWithNoMigration(t *testing.T) {
	topics := []TopicSpec{
		{Name: "a", PartitionCount: 2},
		{Name: "b", PartitionCount: 2},
		{Name: "c", PartitionCount: 4},
	}
	members := []Member{
		{ID: "x", Subscriptions: []string{"a"}, Owned: claimsFor("a", 2, 7)},
		{ID: "y", Subscriptions: []string{"a", "b"}, Owned: claimsFor("b", 2, 7)},
		{ID: "z", Subscriptions: []string{"b", "c"}, Owned: claimsFor("c", 4, 7)},
	}

	result, err := (Assignor{}).Evaluate(members, topics)
	if err != nil {
		t.Fatalf("Evaluate: %v", err)
	}
	if result.Migrations != 0 {
		t.Fatalf("migrations = %d, want 0", result.Migrations)
	}
	wantCounts := map[string]int{"x": 2, "y": 2, "z": 4}
	if !reflect.DeepEqual(result.Counts, wantCounts) {
		t.Fatalf("counts = %#v, want %#v", result.Counts, wantCounts)
	}
	if ok, err := CheckBalance(result.Assignment, members, topics); err != nil || !ok {
		t.Fatalf("CheckBalance = %v, %v; want true, nil", ok, err)
	}
}

func TestHighestGenerationWinsPartitionClaim(t *testing.T) {
	topics := []TopicSpec{{Name: "orders", PartitionCount: 1}}
	members := []Member{
		{
			ID:            "zombie",
			Subscriptions: []string{"orders"},
			Owned:         []Claim{{Partition: part("orders", 0), Generation: 2}},
		},
		{
			ID:            "current",
			Subscriptions: []string{"orders"},
			Owned:         []Claim{{Partition: part("orders", 0), Generation: 9}},
		},
	}

	owners, err := ResolveOwners(members, topics)
	if err != nil {
		t.Fatalf("ResolveOwners: %v", err)
	}
	owner := owners[part("orders", 0)]
	if owner.MemberID != "current" || owner.Generation != 9 {
		t.Fatalf("resolved owner = %#v, want current@9", owner)
	}
	assignment, err := Assign(members, topics)
	if err != nil {
		t.Fatalf("Assign: %v", err)
	}
	if got := ownerOf(assignment, part("orders", 0)); got != "current" {
		t.Fatalf("assigned owner = %q, want current", got)
	}
	if got := ownerOf(assignment, part("orders", 0)); got == "zombie" {
		t.Fatal("stale generation received the partition")
	}
}

func TestRackAwareBreaksEqualMigrationTie(t *testing.T) {
	topics := []TopicSpec{{
		Name:           "orders",
		PartitionCount: 2,
		Racks: map[int][]string{
			0: {"rack-b"},
			1: {"rack-a"},
		},
	}}
	members := []Member{
		{
			ID:            "a",
			Subscriptions: []string{"orders"},
			RackID:        "rack-a",
			Owned: []Claim{
				{Partition: part("orders", 0), Generation: 3},
				{Partition: part("orders", 1), Generation: 3},
			},
		},
		{
			ID:            "b",
			Subscriptions: []string{"orders"},
			RackID:        "rack-b",
		},
	}

	result, err := (Assignor{RackAware: true}).Evaluate(members, topics)
	if err != nil {
		t.Fatalf("Evaluate: %v", err)
	}
	if result.Migrations != 1 {
		t.Fatalf("migrations = %d, want exactly 1", result.Migrations)
	}
	if result.RackMatches != 2 {
		t.Fatalf("rack matches = %d, want 2", result.RackMatches)
	}
	if got := ownerOf(result.Assignment, part("orders", 0)); got != "b" {
		t.Fatalf("orders-0 owner = %q, want b (rack-b)", got)
	}
	if got := ownerOf(result.Assignment, part("orders", 1)); got != "a" {
		t.Fatalf("orders-1 owner = %q, want a (rack-a)", got)
	}
}

func TestRackAwareMultiMoveNeighborhood(t *testing.T) {
	topics := []TopicSpec{
		{Name: "t0", PartitionCount: 2, Racks: map[int][]string{0: {"r1"}, 1: {"r1"}}},
		{Name: "t1", PartitionCount: 2, Racks: map[int][]string{0: {"r1"}, 1: {"r1"}}},
		{Name: "t2", PartitionCount: 1, Racks: map[int][]string{0: {"r0"}}},
	}
	members := []Member{
		{ID: "m0", Subscriptions: []string{"t2"}, RackID: "r1"},
		{ID: "m1", Subscriptions: []string{"t1", "t2"}, RackID: "r0"},
		{
			ID:            "m2",
			Subscriptions: []string{"t0", "t2"},
			RackID:        "r0",
			Owned:         []Claim{{Partition: part("t2", 0), Generation: 3}},
		},
		{
			ID:            "m3",
			Subscriptions: []string{"t0", "t1", "t2"},
			RackID:        "r1",
			Owned: []Claim{
				{Partition: part("t0", 1), Generation: 1},
				{Partition: part("t1", 0), Generation: 3},
				{Partition: part("t1", 1), Generation: 1},
			},
		},
	}

	result, err := (Assignor{RackAware: true}).Evaluate(members, topics)
	if err != nil {
		t.Fatalf("Evaluate: %v", err)
	}
	if result.Migrations != 2 {
		t.Fatalf("migrations = %d, want 2", result.Migrations)
	}
	if result.RackMatches != 3 {
		t.Fatalf("rack matches = %d, want 3", result.RackMatches)
	}
	if ok, err := CheckBalance(result.Assignment, members, topics); err != nil || !ok {
		t.Fatalf("CheckBalance = %v, %v; want true, nil", ok, err)
	}
}

func TestUnsubscribedTopicPartitionsNeedSubscriber(t *testing.T) {
	topics := []TopicSpec{{Name: "orphan", PartitionCount: 2}}
	members := []Member{{ID: "m", Subscriptions: []string{"other"}}}
	// "other" is intentionally unknown to exercise deterministic validation;
	// then check the no-subscriber path with a valid empty group.
	if _, err := Assign(members, topics); !errors.Is(err, ErrUnknownTopic) {
		t.Fatalf("Assign error = %v, want ErrUnknownTopic", err)
	}
	if _, err := Assign(nil, topics); !errors.Is(err, ErrNoSubscriber) {
		t.Fatalf("Assign error = %v, want ErrNoSubscriber", err)
	}
}
