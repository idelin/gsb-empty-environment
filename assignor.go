package kip848

import (
	"sort"
)

// UniformAssignor is a sticky, global-count assignor. It starts with each
// member's current valid assignment, fills unassigned partitions, and then
// moves only enough partitions to make the maximum and minimum member loads
// differ by at most one (when the subscriptions allow it).
type UniformAssignor struct{}

func (UniformAssignor) Name() string {
	return string(Uniform)
}

func (UniformAssignor) Assign(members []MemberInfo, partitions []TopicPartition) map[string]PartitionSet {
	members = normalizeMembers(members)
	result := emptyAssignment(members)
	if len(members) == 0 {
		return result
	}

	byID := make(map[string]MemberInfo, len(members))
	load := make(map[string]int, len(members))
	for _, member := range members {
		byID[member.ID] = member
	}

	partitions = normalizePartitions(partitions)
	partitionSet := make(map[TopicPartition]struct{}, len(partitions))
	for _, tp := range partitions {
		partitionSet[tp] = struct{}{}
	}

	owner := make(map[TopicPartition]string, len(partitions))

	// Preserve valid current ownership first. This is what makes the assignor
	// sticky and minimizes unnecessary movement.
	for _, member := range members {
		for _, tp := range member.Current.Sorted() {
			if _, valid := partitionSet[tp]; !valid {
				continue
			}
			if !member.Subscribed(tp.Topic) {
				continue
			}
			if _, alreadyOwned := owner[tp]; alreadyOwned {
				continue
			}
			owner[tp] = member.ID
			result[member.ID].Add(tp)
			load[member.ID]++
		}
	}

	// Any partition without an owner is placed with the currently least
	// loaded eligible member. Ties are resolved by member ID.
	for _, tp := range partitions {
		if _, ok := owner[tp]; ok {
			continue
		}
		target := leastLoadedEligible(members, load, tp.Topic)
		if target == "" {
			continue
		}
		owner[tp] = target
		result[target].Add(tp)
		load[target]++
	}

	// Rebalance. Every move decreases the sum of squared loads, so this loop
	// terminates. A move is only made when there is an eligible destination
	// and the source has a partition it can give away.
	for {
		sources := append([]MemberInfo(nil), members...)
		sort.SliceStable(sources, func(i, j int) bool {
			if load[sources[i].ID] != load[sources[j].ID] {
				return load[sources[i].ID] > load[sources[j].ID]
			}
			return sources[i].ID < sources[j].ID
		})

		moved := false
		for _, source := range sources {
			if load[source.ID] == 0 {
				continue
			}
			destinations := append([]MemberInfo(nil), members...)
			sort.SliceStable(destinations, func(i, j int) bool {
				if load[destinations[i].ID] != load[destinations[j].ID] {
					return load[destinations[i].ID] < load[destinations[j].ID]
				}
				return destinations[i].ID < destinations[j].ID
			})
			for _, destination := range destinations {
				if destination.ID == source.ID {
					continue
				}
				if load[source.ID]-load[destination.ID] < 2 {
					break
				}
				tp, ok := movablePartition(result[source.ID], byID[destination.ID])
				if !ok {
					continue
				}
				result[source.ID].Remove(tp)
				result[destination.ID].Add(tp)
				owner[tp] = destination.ID
				load[source.ID]--
				load[destination.ID]++
				moved = true
				break
			}
			if moved {
				break
			}
		}
		if !moved {
			break
		}
	}

	return result
}

// RangeAssignor assigns contiguous topic ranges. Ranges are laid out in
// member ID order, with the extra partition of each topic given to a current
// owner whenever possible. Across topics, extra partitions are distributed
// evenly so homogeneous subscriptions remain balanced within one partition.
type RangeAssignor struct{}

func (RangeAssignor) Name() string {
	return string(Range)
}

func (RangeAssignor) Assign(members []MemberInfo, partitions []TopicPartition) map[string]PartitionSet {
	members = normalizeMembers(members)
	result := emptyAssignment(members)
	if len(members) == 0 {
		return result
	}

	partitions = normalizePartitions(partitions)
	byTopic := make(map[string][]TopicPartition)
	for _, tp := range partitions {
		byTopic[tp.Topic] = append(byTopic[tp.Topic], tp)
	}
	topics := make([]string, 0, len(byTopic))
	for topic := range byTopic {
		sort.Slice(byTopic[topic], func(i, j int) bool {
			return byTopic[topic][i].Partition < byTopic[topic][j].Partition
		})
		topics = append(topics, topic)
	}
	sort.Strings(topics)

	currentOwner := make(map[TopicPartition]string)
	for _, member := range members {
		for _, tp := range member.Current.Sorted() {
			if !member.Subscribed(tp.Topic) {
				continue
			}
			if _, exists := currentOwner[tp]; !exists {
				currentOwner[tp] = member.ID
			}
		}
	}

	homogeneous := true
	for _, topic := range topics {
		eligible := eligibleMembers(members, topic)
		if len(eligible) == 0 {
			continue
		}
		for _, member := range members {
			if !member.Subscribed(topic) {
				homogeneous = false
				break
			}
		}
		if !homogeneous {
			break
		}
	}

	if homogeneous {
		return rangeAssignHomogeneous(members, topics, byTopic, currentOwner)
	}

	// With heterogeneous subscriptions, global balance may be impossible.
	// Fall back to per-topic range balancing, still minimizing migration for
	// the contiguous ranges that eligibility permits.
	for _, topic := range topics {
		topicPartitions := byTopic[topic]
		eligible := eligibleMembers(members, topic)
		if len(eligible) == 0 {
			continue
		}
		counts, _, ok := rangeCounts(topicPartitions, eligible, currentOwner)
		if !ok {
			// This cannot happen for base/base+1 counts without quotas, but
			// keep a safe deterministic fallback.
			counts = make(map[string]int, len(eligible))
			base := len(topicPartitions) / len(eligible)
			for _, member := range eligible {
				counts[member.ID] = base
			}
		}

		next := 0
		for _, member := range eligible {
			for i := 0; i < counts[member.ID]; i++ {
				result[member.ID].Add(topicPartitions[next])
				next++
			}
		}
	}

	return result
}

func rangeAssignHomogeneous(
	members []MemberInfo,
	topics []string,
	byTopic map[string][]TopicPartition,
	currentOwner map[TopicPartition]string,
) map[string]PartitionSet {
	result := emptyAssignment(members)
	countsByTopic := make(map[string]map[string]int, len(topics))
	costByTopic := make(map[string]int, len(topics))
	loads := make(map[string]int, len(members))
	for _, topic := range topics {
		topicPartitions := byTopic[topic]
		if len(topicPartitions) == 0 {
			countsByTopic[topic] = make(map[string]int)
			continue
		}
		counts, cost, ok := rangeCounts(topicPartitions, members, currentOwner)
		if !ok {
			counts = make(map[string]int, len(members))
			base := len(topicPartitions) / len(members)
			extra := len(topicPartitions) % len(members)
			for i, member := range members {
				counts[member.ID] = base
				if i < extra {
					counts[member.ID]++
				}
			}
			cost = rangeCountsCost(topicPartitions, members, currentOwner, counts)
		}
		countsByTopic[topic] = counts
		costByTopic[topic] = cost
		for _, member := range members {
			loads[member.ID] += counts[member.ID]
		}
	}

	// Per-topic minimal-migration ranges can leave total loads off by more
	// than one (for example, many single-partition topics). Move one extra
	// partition at a time from a maximum-load member to a minimum-load
	// member, choosing the topic whose range migration cost increases least.
	maxIterations := len(members)*len(topics) + 1
	for iteration := 0; iteration < maxIterations; iteration++ {
		ordered := append([]MemberInfo(nil), members...)
		sort.SliceStable(ordered, func(i, j int) bool {
			if loads[ordered[i].ID] != loads[ordered[j].ID] {
				return loads[ordered[i].ID] > loads[ordered[j].ID]
			}
			return ordered[i].ID < ordered[j].ID
		})
		high := ordered[0]
		low := ordered[len(ordered)-1]
		if loads[high.ID]-loads[low.ID] <= 1 {
			break
		}

		bestTopic := ""
		bestCost := int(^uint(0) >> 1)
		var bestCounts map[string]int
		for _, topic := range topics {
			topicPartitions := byTopic[topic]
			if len(topicPartitions) == 0 {
				continue
			}
			counts := countsByTopic[topic]
			base := len(topicPartitions) / len(members)
			if counts[high.ID] <= base || counts[low.ID] > base {
				continue
			}
			candidateCounts := cloneIntMap(counts)
			candidateCounts[high.ID]--
			candidateCounts[low.ID]++
			cost := rangeCountsCost(topicPartitions, members, currentOwner, candidateCounts)
			delta := cost - costByTopic[topic]
			if bestTopic == "" || delta < bestCost ||
				(delta == bestCost && topic < bestTopic) {
				bestTopic = topic
				bestCost = delta
				bestCounts = candidateCounts
			}
		}
		if bestTopic == "" {
			break
		}
		costByTopic[bestTopic] = costByTopic[bestTopic] + bestCost
		countsByTopic[bestTopic] = bestCounts
		loads[high.ID]--
		loads[low.ID]++
	}

	for _, topic := range topics {
		counts := countsByTopic[topic]
		next := 0
		for _, member := range members {
			for i := 0; i < counts[member.ID]; i++ {
				result[member.ID].Add(byTopic[topic][next])
				next++
			}
		}
	}
	return result
}

// rangeCounts computes the minimum-migration contiguous range counts for one
// topic. If remaining is non-nil, it limits how many extra (base+1) blocks a
// member may still take across the current target computation.
func rangeCounts(
	partitions []TopicPartition,
	eligible []MemberInfo,
	currentOwner map[TopicPartition]string,
) (map[string]int, int, bool) {
	m := len(eligible)
	n := len(partitions)
	counts := make(map[string]int, m)
	if m == 0 {
		if n == 0 {
			return counts, 0, true
		}
		return nil, 0, false
	}
	base := n / m
	extra := n % m

	// Prefix cost: assigning partitions [0,pos) to member i costs prefix[i][pos].
	prefix := make(map[string][]int, m)
	for _, member := range eligible {
		costs := make([]int, n+1)
		for pos, tp := range partitions {
			costs[pos+1] = costs[pos]
			if currentOwner[tp] != member.ID {
				costs[pos+1]++
			}
		}
		prefix[member.ID] = costs
	}

	parents := make([]map[int]rangeDPState, m)
	current := map[int]int{0: 0}
	for i, member := range eligible {
		next := make(map[int]int)
		parents[i] = make(map[int]rangeDPState)
		minPos := base * i
		maxPos := (base + 1) * i
		for pos, cost := range current {
			if pos < minPos || pos > maxPos {
				continue
			}
			for _, block := range []int{base, base + 1} {
				if block < base || (block == base+1 && base == 0 && extra == 0) {
					continue
				}
				if block == base+1 && extra == 0 {
					continue
				}
				end := pos + block
				if end > n {
					continue
				}
				remainingMembers := m - i - 1
				left := n - end
				if left < base*remainingMembers || left > (base+1)*remainingMembers {
					continue
				}
				newCost := cost + prefix[member.ID][end] - prefix[member.ID][pos]
				old, exists := next[end]
				if !exists || newCost < old ||
					(newCost == old && prefersBlock(parents[i][end], pos, block)) {
					next[end] = newCost
					parents[i][end] = rangeDPState{cost: newCost, prevPos: pos, count: block}
				}
			}
		}
		current = next
	}
	totalCost, ok := current[n]
	if !ok {
		return nil, 0, false
	}
	pos := n
	for i := m - 1; i >= 0; i-- {
		parent, exists := parents[i][pos]
		if !exists {
			return nil, 0, false
		}
		counts[eligible[i].ID] = parent.count
		pos = parent.prevPos
	}
	return counts, totalCost, true
}

func rangeCountsCost(
	partitions []TopicPartition,
	eligible []MemberInfo,
	currentOwner map[TopicPartition]string,
	counts map[string]int,
) int {
	pos := 0
	cost := 0
	for _, member := range eligible {
		for i := 0; i < counts[member.ID] && pos < len(partitions); i++ {
			if currentOwner[partitions[pos]] != member.ID {
				cost++
			}
			pos++
		}
	}
	if pos != len(partitions) {
		return int(^uint(0) >> 1)
	}
	return cost
}

type rangeDPState struct {
	cost    int
	prevPos int
	count   int
}

func prefersBlock(existing rangeDPState, pos, block int) bool {
	if existing.count == 0 {
		return true
	}
	// Prefer shorter (base) blocks on a tie. This keeps extra partitions on
	// later members only when it does not cost a migration.
	if block != existing.count {
		return block < existing.count
	}
	return pos < existing.prevPos
}

func cloneIntMap(source map[string]int) map[string]int {
	clone := make(map[string]int, len(source))
	for key, value := range source {
		clone[key] = value
	}
	return clone
}

// AssignUniform is a package-level convenience wrapper.
func AssignUniform(members []MemberInfo, partitions []TopicPartition) map[string]PartitionSet {
	return UniformAssignor{}.Assign(members, partitions)
}

// AssignRange is a package-level convenience wrapper.
func AssignRange(members []MemberInfo, partitions []TopicPartition) map[string]PartitionSet {
	return RangeAssignor{}.Assign(members, partitions)
}

func normalizeMembers(members []MemberInfo) []MemberInfo {
	normalized := make([]MemberInfo, len(members))
	for i, member := range members {
		normalized[i] = member
		if normalized[i].Current == nil {
			normalized[i].Current = make(PartitionSet)
		}
	}
	sort.SliceStable(normalized, func(i, j int) bool {
		return normalized[i].ID < normalized[j].ID
	})
	return normalized
}

func normalizePartitions(partitions []TopicPartition) []TopicPartition {
	seen := make(map[TopicPartition]struct{}, len(partitions))
	normalized := make([]TopicPartition, 0, len(partitions))
	for _, tp := range partitions {
		if _, ok := seen[tp]; ok {
			continue
		}
		seen[tp] = struct{}{}
		normalized = append(normalized, tp)
	}
	SortPartitions(normalized)
	return normalized
}

func emptyAssignment(members []MemberInfo) map[string]PartitionSet {
	assignment := make(map[string]PartitionSet, len(members))
	for _, member := range members {
		assignment[member.ID] = make(PartitionSet)
	}
	return assignment
}

func eligibleMembers(members []MemberInfo, topic string) []MemberInfo {
	eligible := make([]MemberInfo, 0, len(members))
	for _, member := range members {
		if member.Subscribed(topic) {
			eligible = append(eligible, member)
		}
	}
	return eligible
}

func leastLoadedEligible(members []MemberInfo, load map[string]int, topic string) string {
	bestID := ""
	bestLoad := 0
	for _, member := range members {
		if !member.Subscribed(topic) {
			continue
		}
		if bestID == "" || load[member.ID] < bestLoad ||
			(load[member.ID] == bestLoad && member.ID < bestID) {
			bestID = member.ID
			bestLoad = load[member.ID]
		}
	}
	return bestID
}

func movablePartition(partitions PartitionSet, destination MemberInfo) (TopicPartition, bool) {
	for _, tp := range partitions.Sorted() {
		if destination.Subscribed(tp.Topic) {
			return tp, true
		}
	}
	return TopicPartition{}, false
}
