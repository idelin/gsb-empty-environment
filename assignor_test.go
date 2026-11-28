package kip848

import (
	"fmt"
	"math/rand"
	"sort"
	"testing"
)

func memberInfo(id string, topics []string, current ...TopicPartition) MemberInfo {
	return MemberInfo{
		ID:           id,
		Subscription: topics,
		Current:      NewPartitionSet(current...),
	}
}

func partitions(topic string, count int) []TopicPartition {
	result := make([]TopicPartition, count)
	for i := range result {
		result[i] = TopicPartition{Topic: topic, Partition: int32(i)}
	}
	return result
}

func checkCoverage(t *testing.T, members []MemberInfo, all []TopicPartition, result map[string]PartitionSet) {
	t.Helper()
	eligible := make(map[TopicPartition]bool)
	subscribed := make(map[string]map[string]bool)
	for _, member := range members {
		subscribed[member.ID] = make(map[string]bool)
		for _, topic := range member.Subscription {
			subscribed[member.ID][topic] = true
		}
	}
	for _, tp := range all {
		for _, member := range members {
			if subscribed[member.ID][tp.Topic] {
				eligible[tp] = true
				break
			}
		}
	}
	seen := make(map[TopicPartition]string)
	for _, member := range members {
		for _, tp := range result[member.ID].Sorted() {
			if !subscribed[member.ID][tp.Topic] {
				t.Fatalf("member %s received unsubscribed partition %s", member.ID, tp)
			}
			if previous, exists := seen[tp]; exists {
				t.Fatalf("partition %s assigned to %s and %s", tp, previous, member.ID)
			}
			seen[tp] = member.ID
		}
	}
	for tp := range eligible {
		if _, ok := seen[tp]; !ok {
			t.Fatalf("eligible partition %s was not assigned", tp)
		}
	}
	for tp := range seen {
		if !eligible[tp] {
			t.Fatalf("ineligible partition %s was assigned", tp)
		}
	}
}

func checkBalanced(t *testing.T, result map[string]PartitionSet, tolerance int) {
	t.Helper()
	minLoad := int(^uint(0) >> 1)
	maxLoad := 0
	for _, assignment := range result {
		load := assignment.Len()
		if load < minLoad {
			minLoad = load
		}
		if load > maxLoad {
			maxLoad = load
		}
	}
	if maxLoad-minLoad > tolerance {
		t.Fatalf("load differs by %d (min=%d max=%d), tolerance %d",
			maxLoad-minLoad, minLoad, maxLoad, tolerance)
	}
}

func countMoves(members []MemberInfo, result map[string]PartitionSet) int {
	currentOwner := make(map[TopicPartition]string)
	for _, member := range members {
		for tp := range member.Current {
			currentOwner[tp] = member.ID
		}
	}
	moves := 0
	for id, assignment := range result {
		for tp := range assignment {
			if currentOwner[tp] != id {
				moves++
			}
		}
	}
	return moves
}

func TestUniformStickyJoinMovesOnlyRequiredPartitions(t *testing.T) {
	members := []MemberInfo{
		memberInfo("A", []string{"t"}, TP("t", 0), TP("t", 1)),
		memberInfo("B", []string{"t"}, TP("t", 2), TP("t", 3)),
		memberInfo("C", []string{"t"}),
	}
	all := partitions("t", 4)
	result := UniformAssignor{}.Assign(members, all)

	checkCoverage(t, members, all, result)
	checkBalanced(t, result, 1)
	if moves := countMoves(members, result); moves != 1 {
		t.Fatalf("uniform join moved %d partitions, want minimum 1: %v", moves, result)
	}
	if result["A"].Len() < 1 || result["B"].Len() < 1 || result["C"].Len() < 1 {
		t.Fatalf("all members should have partitions: %v", result)
	}
}

func TestUniformRebalanceAfterMemberLoss(t *testing.T) {
	members := []MemberInfo{
		memberInfo("A", []string{"t"}, TP("t", 0), TP("t", 1)),
		memberInfo("C", []string{"t"}),
	}
	all := partitions("t", 5)
	result := UniformAssignor{}.Assign(members, all)
	checkCoverage(t, members, all, result)
	checkBalanced(t, result, 1)
	// B disappeared from the input but its old ownership is ignored by the
	// assignor; the result must still cover every partition.
	if result["A"].Len()+result["C"].Len() != 5 {
		t.Fatalf("replacement assignment = %v", result)
	}
}

func TestUniformBalancesGlobally(t *testing.T) {
	members := []MemberInfo{
		memberInfo("A", []string{"t"}, partitions("t", 7)...),
		memberInfo("B", []string{"t"}),
		memberInfo("C", []string{"t"}),
	}
	all := partitions("t", 7)
	result := UniformAssignor{}.Assign(members, all)
	checkCoverage(t, members, all, result)
	checkBalanced(t, result, 1)
	if moves := countMoves(members, result); moves != 4 {
		t.Fatalf("uniform moved %d partitions, want 4: %v", moves, result)
	}
}

func TestRangeStickyJoinMovesOnlyRequiredPartitions(t *testing.T) {
	members := []MemberInfo{
		memberInfo("A", []string{"t"}, TP("t", 0), TP("t", 1)),
		memberInfo("B", []string{"t"}, TP("t", 2), TP("t", 3)),
		memberInfo("C", []string{"t"}),
	}
	all := partitions("t", 4)
	result := RangeAssignor{}.Assign(members, all)
	checkCoverage(t, members, all, result)
	checkBalanced(t, result, 1)
	if moves := countMoves(members, result); moves != 1 {
		t.Fatalf("range join moved %d partitions, want minimum 1: %v", moves, result)
	}
	checkContiguousRanges(t, result)
}

func TestRangeStickyJoinAtFrontStillMovesMinimum(t *testing.T) {
	members := []MemberInfo{
		memberInfo("0", []string{"t"}),
		memberInfo("A", []string{"t"}, TP("t", 0), TP("t", 1)),
		memberInfo("B", []string{"t"}, TP("t", 2), TP("t", 3)),
	}
	all := partitions("t", 4)
	result := RangeAssignor{}.Assign(members, all)
	checkCoverage(t, members, all, result)
	checkBalanced(t, result, 1)
	checkContiguousRanges(t, result)
	if moves := countMoves(members, result); moves != 1 {
		t.Fatalf("range join at front moved %d partitions, want minimum 1: %v", moves, result)
	}
}

func TestRangeMultipleTopicsStayBalancedAndContiguous(t *testing.T) {
	members := []MemberInfo{
		memberInfo("A", []string{"a", "b"}, TP("a", 0), TP("a", 1), TP("b", 0), TP("b", 1)),
		memberInfo("B", []string{"a", "b"}),
		memberInfo("C", []string{"a", "b"}),
	}
	all := append(partitions("a", 2), partitions("b", 2)...)
	result := RangeAssignor{}.Assign(members, all)
	checkCoverage(t, members, all, result)
	checkBalanced(t, result, 1)
	checkContiguousRanges(t, result)
}

func TestRangeManySinglePartitionTopicsBalance(t *testing.T) {
	topics := []string{"a", "b", "c", "d", "e"}
	all := make([]TopicPartition, 0, len(topics))
	for _, topic := range topics {
		all = append(all, TP(topic, 0))
	}
	members := []MemberInfo{
		memberInfo("A", topics, all...),
		memberInfo("B", topics),
		memberInfo("C", topics),
	}
	result := RangeAssignor{}.Assign(members, all)
	checkCoverage(t, members, all, result)
	checkBalanced(t, result, 1)
	checkContiguousRanges(t, result)
}

func TestAssignorsRespectHeterogeneousSubscriptions(t *testing.T) {
	members := []MemberInfo{
		memberInfo("A", []string{"a", "b"}),
		memberInfo("B", []string{"a"}),
	}
	all := append(partitions("a", 3), partitions("b", 2)...)
	for _, assignor := range []Assignor{UniformAssignor{}, RangeAssignor{}} {
		result := assignor.Assign(members, all)
		checkCoverage(t, members, all, result)
		for tp := range result["B"] {
			if tp.Topic != "a" {
				t.Fatalf("%s gave B unsubscribed topic %s", assignor.Name(), tp.Topic)
			}
		}
	}
}

func TestRangeBalancesAcrossManyTopicsWithExistingOwnership(t *testing.T) {
	members := []MemberInfo{
		memberInfo("A", []string{"a", "b", "c"}),
		memberInfo("B", []string{"a", "b", "c"}),
		memberInfo("C", []string{"a", "b", "c"}),
	}
	all := append(append(partitions("a", 2), partitions("b", 2)...), partitions("c", 1)...)
	for _, tp := range all {
		members[0].Current.Add(tp)
	}
	result := RangeAssignor{}.Assign(members, all)
	checkCoverage(t, members, all, result)
	checkBalanced(t, result, 1)
	checkContiguousRanges(t, result)
	if moves := countMoves(members, result); moves != 3 {
		t.Fatalf("range rebalance moved %d partitions, want 3: %v", moves, result)
	}
}

func TestAssignorRandomizedInvariants(t *testing.T) {
	random := rand.New(rand.NewSource(848))
	strategies := []struct {
		name     string
		assignor Assignor
		rangeish bool
	}{
		{name: "uniform", assignor: UniformAssignor{}},
		{name: "range", assignor: RangeAssignor{}, rangeish: true},
	}
	for iteration := 0; iteration < 400; iteration++ {
		memberCount := 1 + random.Intn(5)
		topics := []string{"a", "b", "c"}[:1+random.Intn(3)]
		var all []TopicPartition
		for _, topic := range topics {
			all = append(all, partitions(topic, random.Intn(8))...)
		}
		members := make([]MemberInfo, memberCount)
		for i := range members {
			members[i] = memberInfo(fmt.Sprintf("m%d", i), topics)
		}
		for _, tp := range all {
			if random.Intn(4) != 0 {
				owner := &members[random.Intn(memberCount)]
				owner.Current.Add(tp)
			}
		}
		for _, strategy := range strategies {
			result := strategy.assignor.Assign(members, all)
			checkCoverage(t, members, all, result)
			checkBalanced(t, result, 1)
			if strategy.rangeish {
				checkContiguousRanges(t, result)
			}
		}
	}
}

func TestUnknownStrategyRejected(t *testing.T) {
	if _, err := NewAssignor("round-robin"); err == nil {
		t.Fatal("unknown strategy unexpectedly accepted")
	}
}

func checkContiguousRanges(t *testing.T, result map[string]PartitionSet) {
	t.Helper()
	for id, assignment := range result {
		byTopic := assignment.ByTopic()
		for topic, numbers := range byTopic {
			sort.Slice(numbers, func(i, j int) bool { return numbers[i] < numbers[j] })
			for i := 1; i < len(numbers); i++ {
				if numbers[i] != numbers[i-1]+1 {
					t.Fatalf("member %s topic %s has non-contiguous range %v",
						id, topic, numbers)
				}
			}
		}
	}
}
