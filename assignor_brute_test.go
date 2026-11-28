package kip848

import (
	"fmt"
	"math/rand"
	"testing"
)

func TestUniformMatchesBruteForceMinimumMigrations(t *testing.T) {
	random := rand.New(rand.NewSource(1917))
	for iteration := 0; iteration < 80; iteration++ {
		memberCount := 1 + random.Intn(4)
		partitionCount := random.Intn(7) + 1
		members := make([]MemberInfo, memberCount)
		for i := range members {
			members[i] = memberInfo(fmt.Sprintf("m%d", i), []string{"t"})
		}
		all := partitions("t", partitionCount)
		current := make(map[TopicPartition]string)
		for _, tp := range all {
			if random.Intn(3) != 0 {
				owner := random.Intn(memberCount)
				members[owner].Current.Add(tp)
				current[tp] = members[owner].ID
			}
		}
		result := UniformAssignor{}.Assign(members, all)
		got := countMoves(members, result)
		want := bruteForceMinimumMoves(members, all, current, false)
		if got != want {
			t.Fatalf("uniform moves=%d want=%d members=%v result=%v",
				got, want, current, result)
		}
	}
}

func TestRangeMatchesBruteForceMinimumContiguousMigrations(t *testing.T) {
	random := rand.New(rand.NewSource(2718))
	for iteration := 0; iteration < 80; iteration++ {
		memberCount := 1 + random.Intn(4)
		partitionCount := random.Intn(7) + 1
		members := make([]MemberInfo, memberCount)
		for i := range members {
			members[i] = memberInfo(fmt.Sprintf("m%d", i), []string{"t"})
		}
		all := partitions("t", partitionCount)
		current := make(map[TopicPartition]string)
		for _, tp := range all {
			if random.Intn(3) != 0 {
				owner := random.Intn(memberCount)
				members[owner].Current.Add(tp)
				current[tp] = members[owner].ID
			}
		}
		result := RangeAssignor{}.Assign(members, all)
		got := countMoves(members, result)
		want := bruteForceMinimumMoves(members, all, current, true)
		if got != want {
			t.Fatalf("range moves=%d want=%d members=%v result=%v",
				got, want, current, result)
		}
	}
}

func bruteForceMinimumMoves(
	members []MemberInfo,
	all []TopicPartition,
	current map[TopicPartition]string,
	contiguous bool,
) int {
	best := int(^uint(0) >> 1)
	assignment := make([]int, len(all))
	var search func(index int)
	search = func(index int) {
		if index == len(all) {
			loads := make([]int, len(members))
			for _, member := range assignment {
				loads[member]++
			}
			minLoad, maxLoad := loads[0], loads[0]
			for _, load := range loads {
				if load < minLoad {
					minLoad = load
				}
				if load > maxLoad {
					maxLoad = load
				}
			}
			if maxLoad-minLoad > 1 {
				return
			}
			if contiguous {
				// Standard Range lays blocks out in member ID order.
				for position := 1; position < len(assignment); position++ {
					if assignment[position] < assignment[position-1] {
						return
					}
				}
			}
			moves := 0
			for position, owner := range assignment {
				if current[all[position]] != members[owner].ID {
					moves++
				}
			}
			if moves < best {
				best = moves
			}
			return
		}
		for member := range members {
			assignment[index] = member
			search(index + 1)
		}
	}
	search(0)
	return best
}
