package cooperative

import (
	"container/heap"
	"fmt"
	"math"
	"sort"
)

// Assignor is a constrained sticky partition assignor. Set RackAware to prefer
// members whose rack ID appears in a partition's replica rack list. Balance and
// stickiness are hard/lexicographically earlier goals: rack affinity is used
// only to break ties among assignments that migrate the same number of
// partitions.
type Assignor struct {
	RackAware bool
}

// AssignResult contains an assignment and the metrics used by the deterministic
// tie-breaking logic.
type AssignResult struct {
	// Assignment is the target assignment for the current active members.
	Assignment Assignment
	// Owners is the generation-fenced current ownership used by the assignor.
	Owners map[Partition]OwnerInfo
	// Migrations is the number of partitions not retained by their valid owner.
	Migrations int
	// RackMatches is the number of assigned partitions placed on a member whose
	// rack ID appears among the partition's replica racks.
	RackMatches int
	// Counts is the number of partitions assigned to each member.
	Counts map[string]int
}

// Assign runs the default sticky assignor without rack awareness.
func Assign(members []Member, topics []TopicSpec) (Assignment, error) {
	return Assignor{}.Assign(members, topics)
}

// AssignRackAware runs the sticky assignor with rack affinity enabled.
func AssignRackAware(members []Member, topics []TopicSpec) (Assignment, error) {
	return Assignor{RackAware: true}.Assign(members, topics)
}

// Assign computes the constrained sticky target assignment.
func (a Assignor) Assign(members []Member, topics []TopicSpec) (Assignment, error) {
	result, err := a.Evaluate(members, topics)
	if err != nil {
		return nil, err
	}
	return result.Assignment, nil
}

// Evaluate computes the target assignment together with preservation and rack
// metrics.
func (a Assignor) Evaluate(members []Member, topics []TopicSpec) (AssignResult, error) {
	in, err := normalize(members, topics)
	if err != nil {
		return AssignResult{}, err
	}
	owners, err := resolveOwnersNormalized(in)
	if err != nil {
		return AssignResult{}, err
	}
	for _, topic := range in.topics {
		if topic.PartitionCount > 0 && len(in.subscribers[topic.Name]) == 0 {
			return AssignResult{}, fmt.Errorf("%w: %q", ErrNoSubscriber, topic.Name)
		}
	}

	result := AssignResult{
		Owners:     owners,
		Assignment: make(Assignment, len(in.members)),
	}
	if len(in.allPartitions) == 0 {
		for _, member := range in.members {
			result.Assignment[member.ID] = []Partition{}
		}
		result.Counts = result.Assignment.Counts()
		result.Migrations = 0
		result.RackMatches = 0
		return result, nil
	}

	var candidates []Assignment
	if flowAssignment, ok := a.componentBalancedFlow(in, owners); ok &&
		a.validCandidate(flowAssignment, in, owners) {
		candidates = append(candidates, a.optimizePlacement(flowAssignment, in, owners))
	}
	stickyAssignment := a.stickyWithLocalRepair(in, owners)
	if a.validCandidate(stickyAssignment, in, owners) {
		candidates = append(candidates, a.optimizePlacement(stickyAssignment, in, owners))
	}

	if len(candidates) == 0 {
		return AssignResult{}, fmt.Errorf(
			"%w: no eligible assignment satisfies the balance constraint",
			ErrUnsatisfiable,
		)
	}

	best := candidates[0]
	bestMetrics := a.measure(best, in, owners)
	for _, candidate := range candidates[1:] {
		candidate = normalizeAssignment(candidate, in)
		metrics := a.measure(candidate, in, owners)
		if betterAssignment(metrics, candidate, bestMetrics, best) {
			best = candidate
			bestMetrics = metrics
		}
	}

	best = normalizeAssignment(best, in)
	result.Assignment = best
	result.Migrations = bestMetrics.migrations
	result.RackMatches = bestMetrics.rackMatches
	result.Counts = best.Counts()
	return result, nil
}

type assignmentMetrics struct {
	migrations  int
	rackMisses  int
	rackMatches int
}

func (a Assignor) measure(assignment Assignment, in normalizedInputs, owners map[Partition]OwnerInfo) assignmentMetrics {
	var metrics assignmentMetrics
	for memberID, partitions := range assignment {
		for _, partition := range partitions {
			owner, owned := owners[partition]
			if owned && owner.MemberID != memberID {
				metrics.migrations++
			}
			if a.RackAware {
				if in.rackMatches(memberID, partition) {
					metrics.rackMatches++
				} else {
					metrics.rackMisses++
				}
			}
		}
	}
	return metrics
}

func betterAssignment(candidate assignmentMetrics, candidateAssignment Assignment,
	best assignmentMetrics, bestAssignment Assignment) bool {
	if candidate.migrations != best.migrations {
		return candidate.migrations < best.migrations
	}
	if candidate.rackMisses != best.rackMisses {
		return candidate.rackMisses < best.rackMisses
	}
	return assignmentLess(candidateAssignment, bestAssignment)
}

func normalizeAssignment(assignment Assignment, in normalizedInputs) Assignment {
	out := make(Assignment, len(in.members))
	for _, member := range in.members {
		partitions := assignment[member.ID]
		if partitions == nil {
			partitions = []Partition{}
		} else {
			cp := make([]Partition, len(partitions))
			copy(cp, partitions)
			partitions = cp
		}
		SortPartitions(partitions)
		out[member.ID] = partitions
	}
	return out
}

func assignmentLess(a, b Assignment) bool {
	members := make([]string, 0, len(a))
	for memberID := range a {
		members = append(members, memberID)
	}
	for memberID := range b {
		if _, exists := a[memberID]; !exists {
			members = append(members, memberID)
		}
	}
	sort.Strings(members)
	for _, memberID := range members {
		ap := a[memberID]
		bp := b[memberID]
		if len(ap) != len(bp) {
			return len(ap) < len(bp)
		}
		for index := range ap {
			if ap[index] != bp[index] {
				return ap[index].Less(bp[index])
			}
		}
	}
	return false
}

func (a Assignor) validCandidate(assignment Assignment, in normalizedInputs, owners map[Partition]OwnerInfo) bool {
	assignment = normalizeAssignment(assignment, in)
	if len(assignment) != len(in.members) {
		return false
	}

	seen := make(map[Partition]struct{}, len(in.allPartitions))
	for memberID, partitions := range assignment {
		if _, exists := in.memberByID[memberID]; !exists {
			return false
		}
		for _, partition := range partitions {
			if _, exists := seen[partition]; exists {
				return false
			}
			seen[partition] = struct{}{}
			if !in.subscribed(memberID, partition.Topic) {
				return false
			}
		}
	}
	if len(seen) != len(in.allPartitions) {
		return false
	}
	return pairwiseBalanced(assignment, in)
}

// CheckBalance reports whether the assignment satisfies the constrained sticky
// balance rule: for any two members A and B, if A holds two or more additional
// partitions and at least one of A's partitions is for a topic B subscribes to,
// then a legal balancing transfer exists and the assignment is invalid.
func CheckBalance(assignment Assignment, members []Member, topics []TopicSpec) (bool, error) {
	in, err := normalize(members, topics)
	if err != nil {
		return false, err
	}
	return pairwiseBalanced(normalizeAssignment(assignment, in), in), nil
}

func pairwiseBalanced(assignment Assignment, in normalizedInputs) bool {
	counts := assignment.Counts()
	for _, high := range in.members {
		highCount := counts[high.ID]
		for _, low := range in.members {
			if high.ID == low.ID || highCount-counts[low.ID] <= 1 {
				continue
			}
			for _, partition := range assignment[high.ID] {
				if in.subscribed(low.ID, partition.Topic) {
					return false
				}
			}
		}
	}
	return true
}

// componentBalancedFlow computes a maximum-stickiness assignment under the
// stronger connected-component balance rule. Every member in a component of
// shared subscriptions receives either floor(N/k) or ceil(N/k) partitions.
// This is always a valid constrained balance solution; the local solver below
// can sometimes retain more partitions when the legal-transfer graph is a
// proper chain rather than a clique.
func (a Assignor) componentBalancedFlow(in normalizedInputs, owners map[Partition]OwnerInfo) (Assignment, bool) {
	memberIndex := make(map[string]int, len(in.members))
	for index, member := range in.members {
		memberIndex[member.ID] = index
	}
	dsu := newDisjointSet(len(in.members))
	for _, topic := range in.topics {
		subscribers := in.subscribers[topic.Name]
		for index := 1; index < len(subscribers); index++ {
			dsu.union(memberIndex[subscribers[0]], memberIndex[subscribers[index]])
		}
	}

	componentMembers := make(map[int]int)
	for index := range in.members {
		componentMembers[dsu.find(index)]++
	}
	componentPartitions := make(map[int]int)
	for _, topic := range in.topics {
		if topic.PartitionCount == 0 {
			continue
		}
		root := dsu.find(memberIndex[in.subscribers[topic.Name][0]])
		componentPartitions[root] += topic.PartitionCount
	}

	capacities := make([]int, len(in.members))
	for index, member := range in.members {
		root := dsu.find(index)
		size := componentMembers[root]
		total := componentPartitions[root]
		if total == 0 || size == 0 {
			capacities[index] = 0
			continue
		}
		capacities[index] = (total + size - 1) / size
		_ = member
	}

	const sourceNode = 0
	partitionBase := 1
	memberBase := partitionBase + len(in.allPartitions)
	sinkNode := memberBase + len(in.members)
	totalNodes := sinkNode + 1

	flow := newMinCostFlow(totalNodes)
	memberRank := make(map[string]int, len(in.members))
	for index, member := range in.members {
		memberRank[member.ID] = index
		flow.addEdge(memberBase+memberRank[member.ID], sinkNode, capacities[memberRank[member.ID]], 0)
	}
	for index := range in.allPartitions {
		flow.addEdge(sourceNode, partitionBase+index, 1, 0)
	}

	// Add member edges in a stable order. The assignment cost makes stickiness
	// dominant over rack affinity, so the flow never trades a retained
	// partition for a merely better rack placement.
	partitionCount := len(in.allPartitions)
	for partitionIndex, partition := range in.allPartitions {
		for _, memberID := range in.subscribers[partition.Topic] {
			lost := 0
			if owner, exists := owners[partition]; exists && owner.MemberID != memberID {
				lost = 1
			}
			rackMiss := 0
			if a.RackAware && !in.rackMatches(memberID, partition) {
				rackMiss = 1
			}
			cost := lost*(partitionCount+1) + rackMiss
			flow.addEdge(
				partitionBase+partitionIndex,
				memberBase+memberRank[memberID],
				1,
				cost,
			)
		}
	}

	sent := flow.minCostMaxFlow(sourceNode, sinkNode, partitionCount)
	if sent != partitionCount {
		return nil, false
	}

	assignment := make(Assignment, len(in.members))
	for _, member := range in.members {
		assignment[member.ID] = []Partition{}
	}
	for partitionIndex, partition := range in.allPartitions {
		node := partitionBase + partitionIndex
		assigned := false
		for _, edgeIndex := range flow.graph[node] {
			edge := &flow.edges[edgeIndex]
			if edge.to < memberBase || edge.to >= sinkNode || edge.capacity != 0 {
				continue
			}
			member := in.members[edge.to-memberBase]
			assignment[member.ID] = append(assignment[member.ID], partition)
			assigned = true
			break
		}
		if !assigned {
			return nil, false
		}
	}
	return normalizeAssignment(assignment, in), true
}

// stickyWithLocalRepair starts from valid current ownership, places unowned
// partitions deterministically, and then performs only balance-improving
// legal transfers. Every transfer lowers the sum of squared member loads, so
// this phase necessarily terminates.
func (a Assignor) stickyWithLocalRepair(in normalizedInputs, owners map[Partition]OwnerInfo) Assignment {
	assignment := make(Assignment, len(in.members))
	counts := make(map[string]int, len(in.members))
	for _, member := range in.members {
		assignment[member.ID] = []Partition{}
	}

	var unowned []Partition
	for _, partition := range in.allPartitions {
		owner, exists := owners[partition]
		if !exists || !in.subscribed(owner.MemberID, partition.Topic) {
			unowned = append(unowned, partition)
			continue
		}
		assignment[owner.MemberID] = append(assignment[owner.MemberID], partition)
		counts[owner.MemberID]++
	}

	// Place new partitions on the least-loaded eligible member, then prefer a
	// rack match, then use the member ID as a deterministic final tie-break.
	for _, partition := range unowned {
		bestMember := ""
		bestRackMatch := false
		bestCount := 0
		for _, memberID := range in.subscribers[partition.Topic] {
			rackMatch := in.rackMatches(memberID, partition)
			count := counts[memberID]
			if bestMember == "" ||
				count < bestCount ||
				(count == bestCount && rackMatch && !bestRackMatch) ||
				(count == bestCount && rackMatch == bestRackMatch && memberID < bestMember) {
				bestMember = memberID
				bestRackMatch = rackMatch
				bestCount = count
			}
		}
		assignment[bestMember] = append(assignment[bestMember], partition)
		counts[bestMember]++
	}

	// Repair all legal-transfer imbalances. Picking the least damaging move
	// first maximizes retained ownership before rack preference is considered.
	for {
		var best *repairMove

		for _, fromMember := range in.members {
			for _, toMember := range in.members {
				if fromMember.ID == toMember.ID {
					continue
				}
				diff := counts[fromMember.ID] - counts[toMember.ID]
				if diff <= 1 {
					continue
				}
				for partitionIndex, partition := range assignment[fromMember.ID] {
					if !in.subscribed(toMember.ID, partition.Topic) {
						continue
					}
					owner, hasOwner := owners[partition]
					lossNow := 0
					if hasOwner && owner.MemberID != fromMember.ID {
						lossNow = 1
					}
					lossAfter := 0
					if hasOwner && owner.MemberID != toMember.ID {
						lossAfter = 1
					}
					deltaLoss := lossAfter - lossNow
					deltaRack := 0
					if a.RackAware {
						now := 0
						if !in.rackMatches(fromMember.ID, partition) {
							now = 1
						}
						after := 0
						if !in.rackMatches(toMember.ID, partition) {
							after = 1
						}
						deltaRack = after - now
					}
					candidate := repairMove{
						partition: partition,
						from:      fromMember.ID,
						to:        toMember.ID,
						fromIndex: partitionIndex,
						deltaLoss: deltaLoss,
						deltaRack: deltaRack,
						diff:      diff,
					}
					if best == nil || betterMove(candidate, *best) {
						best = &candidate
					}
				}
			}
		}
		if best == nil {
			break
		}
		assignment[best.from] = append(
			assignment[best.from][:best.fromIndex],
			assignment[best.from][best.fromIndex+1:]...,
		)
		assignment[best.to] = append(assignment[best.to], best.partition)
		counts[best.from]--
		counts[best.to]++
	}

	// Pull partitions back to their valid owners when the constrained balance
	// rule still permits it. This recovers stickiness that the flow's stronger
	// component-level cap may have unnecessarily discarded.
	for {
		improved := false
		for _, partition := range in.allPartitions {
			owner, exists := owners[partition]
			if !exists {
				continue
			}
			current := ""
			for memberID, partitions := range assignment {
				if containsPartition(partitions, partition) {
					current = memberID
					break
				}
			}
			if current == owner.MemberID || !in.subscribed(owner.MemberID, partition.Topic) {
				continue
			}
			trial := cloneAssignmentForMove(assignment, partition, current, owner.MemberID)
			if pairwiseBalanced(normalizeAssignment(trial, in), in) {
				assignment = trial
				counts[current]--
				counts[owner.MemberID]++
				improved = true
				break
			}
		}
		if !improved {
			break
		}
	}
	return normalizeAssignment(assignment, in)
}

type repairMove struct {
	partition Partition
	from      string
	to        string
	fromIndex int
	deltaLoss int
	deltaRack int
	diff      int
}

func betterMove(candidate, best repairMove) bool {
	if candidate.deltaLoss != best.deltaLoss {
		return candidate.deltaLoss < best.deltaLoss
	}
	if candidate.deltaRack != best.deltaRack {
		return candidate.deltaRack < best.deltaRack
	}
	if candidate.diff != best.diff {
		return candidate.diff > best.diff
	}
	if candidate.from != best.from {
		return candidate.from < best.from
	}
	if candidate.to != best.to {
		return candidate.to < best.to
	}
	if candidate.partition.Topic != best.partition.Topic {
		return candidate.partition.Topic < best.partition.Topic
	}
	return candidate.partition.Index < best.partition.Index
}

func containsPartition(partitions []Partition, partition Partition) bool {
	for _, candidate := range partitions {
		if candidate == partition {
			return true
		}
	}
	return false
}

func cloneAssignmentForMove(assignment Assignment, partition Partition, from, to string) Assignment {
	out := assignment.Clone()
	for index, candidate := range out[from] {
		if candidate == partition {
			out[from] = append(out[from][:index], out[from][index+1:]...)
			break
		}
	}
	out[to] = append(out[to], partition)
	SortPartitions(out[to])
	return out
}

// optimizePlacement performs a bounded exact local search over one- and
// two-move neighborhoods. Intermediate states are allowed to be unbalanced;
// only the final state after each neighborhood move must satisfy the
// constrained balance rule. This matters for rack affinity and retention:
// fixing a rack tie can require temporarily disturbing a pair before another
// transfer restores constrained balance.
//
// The pass is deliberately bounded. Large groups already get a strong
// flow-based assignment, and exhaustive two-move enumeration would become
// quadratic in the number of partition-to-member edges.
func (a Assignor) optimizePlacement(assignment Assignment, in normalizedInputs, owners map[Partition]OwnerInfo) Assignment {
	const (
		maxLocalPartitions = 24
		maxLocalMembers    = 8
		maxLocalMoves      = 160
	)
	if len(in.allPartitions) > maxLocalPartitions || len(in.members) > maxLocalMembers {
		return assignment
	}

	placement := make(map[Partition]string, len(in.allPartitions))
	for memberID, partitions := range assignment {
		for _, partition := range partitions {
			placement[partition] = memberID
		}
	}
	moveCount := 0
	for partition, memberID := range placement {
		for _, target := range in.subscribers[partition.Topic] {
			if target != memberID {
				moveCount++
			}
		}
	}
	if moveCount > maxLocalMoves {
		return assignment
	}
	maxDepth := 2
	if len(in.allPartitions) <= 12 && moveCount <= 48 {
		maxDepth = 3
	}
	if len(in.allPartitions) <= 8 && moveCount <= 32 {
		maxDepth = 4
	}

	current := a.measurePlacement(placement, in, owners)
	for {
		var bestPlacement map[Partition]string
		best := current

		consider := func(candidate map[Partition]string) {
			if !pairwiseBalancedPlacement(candidate, in) {
				return
			}
			metrics := a.measurePlacement(candidate, in, owners)
			if metrics.migrations > current.migrations ||
				(metrics.migrations == current.migrations && metrics.rackMisses >= current.rackMisses) {
				return
			}
			if bestPlacement == nil ||
				metrics.migrations < best.migrations ||
				(metrics.migrations == best.migrations && metrics.rackMisses < best.rackMisses) {
				best = metrics
				bestPlacement = clonePlacement(candidate)
			}
		}

		var search func(depth int, previous Partition, previousFrom string)
		search = func(depth int, previous Partition, previousFrom string) {
			if depth > 0 {
				consider(placement)
			}
			if depth == maxDepth {
				return
			}
			for _, partition := range in.allPartitions {
				from := placement[partition]
				for _, target := range in.subscribers[partition.Topic] {
					if target == from {
						continue
					}
					if depth > 0 && partition == previous && target == previousFrom {
						continue
					}
					placement[partition] = target
					search(depth+1, partition, from)
				}
				placement[partition] = from
			}
		}
		search(0, Partition{}, "")
		if bestPlacement == nil {
			break
		}
		placement = bestPlacement
		current = best
	}
	return placementToAssignment(placement, in)
}

func clonePlacement(placement map[Partition]string) map[Partition]string {
	out := make(map[Partition]string, len(placement))
	for partition, memberID := range placement {
		out[partition] = memberID
	}
	return out
}

func placementToAssignment(placement map[Partition]string, in normalizedInputs) Assignment {
	assignment := make(Assignment, len(in.members))
	for _, member := range in.members {
		assignment[member.ID] = []Partition{}
	}
	for _, partition := range in.allPartitions {
		memberID := placement[partition]
		assignment[memberID] = append(assignment[memberID], partition)
	}
	return normalizeAssignment(assignment, in)
}

func (a Assignor) measurePlacement(placement map[Partition]string, in normalizedInputs, owners map[Partition]OwnerInfo) assignmentMetrics {
	var metrics assignmentMetrics
	for _, partition := range in.allPartitions {
		memberID := placement[partition]
		if owner, owned := owners[partition]; owned && owner.MemberID != memberID {
			metrics.migrations++
		}
		if a.RackAware {
			if in.rackMatches(memberID, partition) {
				metrics.rackMatches++
			} else {
				metrics.rackMisses++
			}
		}
	}
	return metrics
}

func pairwiseBalancedPlacement(placement map[Partition]string, in normalizedInputs) bool {
	counts := make(map[string]int, len(in.members))
	heldTopics := make(map[string]map[string]struct{}, len(in.members))
	for _, member := range in.members {
		heldTopics[member.ID] = make(map[string]struct{})
	}
	for _, partition := range in.allPartitions {
		memberID := placement[partition]
		if memberID == "" {
			return false
		}
		counts[memberID]++
		heldTopics[memberID][partition.Topic] = struct{}{}
	}
	for _, high := range in.members {
		for _, low := range in.members {
			if high.ID == low.ID || counts[high.ID]-counts[low.ID] <= 1 {
				continue
			}
			for _, subscribed := range low.Subscriptions {
				if _, held := heldTopics[high.ID][subscribed]; held {
					return false
				}
			}
		}
	}
	return true
}

func resolveOwnersNormalized(in normalizedInputs) (map[Partition]OwnerInfo, error) {
	owners := make(map[Partition]OwnerInfo, len(in.allPartitions))
	for _, member := range in.members {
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

type disjointSet struct {
	parent []int
	rank   []int
}

func newDisjointSet(size int) *disjointSet {
	dsu := &disjointSet{
		parent: make([]int, size),
		rank:   make([]int, size),
	}
	for index := range dsu.parent {
		dsu.parent[index] = index
	}
	return dsu
}

func (d *disjointSet) find(index int) int {
	if d.parent[index] != index {
		d.parent[index] = d.find(d.parent[index])
	}
	return d.parent[index]
}

func (d *disjointSet) union(a, b int) {
	rootA := d.find(a)
	rootB := d.find(b)
	if rootA == rootB {
		return
	}
	if d.rank[rootA] < d.rank[rootB] {
		rootA, rootB = rootB, rootA
	}
	d.parent[rootB] = rootA
	if d.rank[rootA] == d.rank[rootB] {
		d.rank[rootA]++
	}
}

type flowEdge struct {
	to       int
	reverse  int
	capacity int
	cost     int
}

type minCostFlow struct {
	graph [][]int
	edges []flowEdge
}

func newMinCostFlow(size int) *minCostFlow {
	return &minCostFlow{graph: make([][]int, size)}
}

func (f *minCostFlow) addEdge(from, to, capacity, cost int) int {
	index := len(f.edges)
	f.edges = append(f.edges,
		flowEdge{to: to, reverse: index + 1, capacity: capacity, cost: cost},
		flowEdge{to: from, reverse: index, capacity: 0, cost: -cost},
	)
	f.graph[from] = append(f.graph[from], index)
	f.graph[to] = append(f.graph[to], index+1)
	return index
}

type flowItem struct {
	node int
	dist int
}

type flowHeap []flowItem

func (h flowHeap) Len() int { return len(h) }
func (h flowHeap) Less(i, j int) bool {
	if h[i].dist != h[j].dist {
		return h[i].dist < h[j].dist
	}
	return h[i].node < h[j].node
}
func (h flowHeap) Swap(i, j int) { h[i], h[j] = h[j], h[i] }
func (h *flowHeap) Push(value any) {
	*h = append(*h, value.(flowItem))
}
func (h *flowHeap) Pop() any {
	old := *h
	last := old[len(old)-1]
	*h = old[:len(old)-1]
	return last
}

func (f *minCostFlow) minCostMaxFlow(source, sink, limit int) int {
	const infinity = math.MaxInt / 4
	nodes := len(f.graph)
	potential := make([]int, nodes)
	dist := make([]int, nodes)
	parentNode := make([]int, nodes)
	parentEdge := make([]int, nodes)
	total := 0

	for total < limit {
		for index := range dist {
			dist[index] = infinity
			parentNode[index] = -1
			parentEdge[index] = -1
		}
		dist[source] = 0
		queue := &flowHeap{flowItem{node: source, dist: 0}}
		heap.Init(queue)

		for queue.Len() > 0 {
			item := heap.Pop(queue).(flowItem)
			if item.dist != dist[item.node] {
				continue
			}
			for _, edgeIndex := range f.graph[item.node] {
				edge := &f.edges[edgeIndex]
				if edge.capacity <= 0 {
					continue
				}
				newDist := item.dist + edge.cost + potential[item.node] - potential[edge.to]
				if newDist >= dist[edge.to] {
					continue
				}
				dist[edge.to] = newDist
				parentNode[edge.to] = item.node
				parentEdge[edge.to] = edgeIndex
				heap.Push(queue, flowItem{node: edge.to, dist: newDist})
			}
		}
		if dist[sink] == infinity {
			break
		}
		for node := 0; node < nodes; node++ {
			if dist[node] != infinity {
				potential[node] += dist[node]
			}
		}

		augment := limit - total
		for node := sink; node != source; node = parentNode[node] {
			if node < 0 || parentNode[node] < 0 {
				augment = 0
				break
			}
			edge := &f.edges[parentEdge[node]]
			if edge.capacity < augment {
				augment = edge.capacity
			}
		}
		if augment == 0 {
			break
		}
		for node := sink; node != source; node = parentNode[node] {
			edge := &f.edges[parentEdge[node]]
			edge.capacity -= augment
			f.edges[edge.reverse].capacity += augment
		}
		total += augment
	}
	return total
}
