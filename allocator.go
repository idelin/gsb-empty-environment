package gang

import (
	"fmt"
	"sort"
	"strings"
	"time"
)

const (
	maxSlotCandidates    = 20000
	maxSlotPackingStates = 120000
	maxNodeSearchStates  = 300000
	maxPackingCandidates = 768
)

// PlanGang computes an all-or-nothing placement against an occupancy map. The
// occupancy map is keyed by GPU ID and stores the owning job ID. PlanGang never
// mutates the occupancy map or the topology's allocation state.
func PlanGang(topology *Topology, job Job, occupied map[string]string) (*Allocation, error) {
	return PlanGangWithReservations(topology, job, occupied, nil)
}

// TryAllocate is an alias for PlanGang.
func TryAllocate(topology *Topology, job Job, occupied map[string]string) (*Allocation, error) {
	return PlanGang(topology, job, occupied)
}

// PlanGangWithReservations additionally treats reserved GPUs as unavailable.
// A reservation owned by this same job is ignored, allowing a head-of-line job
// to consume the slots reserved for it.
func PlanGangWithReservations(
	topology *Topology,
	job Job,
	occupied map[string]string,
	reserved map[string]string,
) (*Allocation, error) {
	if err := job.Validate(); err != nil {
		return nil, err
	}
	if err := topology.ensureCompiled(); err != nil {
		return nil, err
	}

	p := &planner{
		topology: topology,
		job:      job,
		occupied: occupied,
		reserved: reserved,
	}
	return p.plan()
}

type workerSlot struct {
	gpus []*GPU
	cost int64
	key  string
}

type domainPlan struct {
	slots    []workerSlot
	cost     int64
	selected []string
	residual int
	key      string
}

type nodePlan struct {
	node       *Node
	slots      []workerSlot
	cost       int64
	selected   []string
	residual   int
	fragmented int
	key        string
}

type planner struct {
	topology *Topology
	job      Job
	occupied map[string]string
	reserved map[string]string
}

func (p *planner) plan() (*Allocation, error) {
	req := p.job.EffectiveTopology()
	nodeFree := make(map[string][]*GPU, len(p.topology.nodeByID))
	totalFree := 0
	for nodeID, node := range p.topology.nodeByID {
		free := p.eligibleFreeGPUs(node)
		nodeFree[nodeID] = free
		totalFree += len(free)
	}
	if totalFree < p.job.TotalGPUs {
		return nil, placementError(
			ErrInsufficientResources,
			p.job,
			fmt.Sprintf("needs %d GPUs, only %d eligible GPUs are free",
				p.job.TotalGPUs, totalFree),
		)
	}

	nodeIDs := make([]string, 0, len(p.topology.nodeByID))
	for id := range p.topology.nodeByID {
		nodeIDs = append(nodeIDs, id)
	}
	sort.Strings(nodeIDs)

	if req == SameRack {
		best, err := p.planSameRack(nodeFree)
		if err != nil {
			return nil, err
		}
		if best != nil {
			return best, nil
		}
		return nil, placementError(
			ErrTopologyUnsatisfiable,
			p.job,
			"no single rack can host the complete gang",
		)
	}

	alloc := p.searchNodeDistribution(nodeFree, nodeIDs)
	if alloc != nil {
		return alloc, nil
	}
	if req == StrictNVLink || req == SameNUMA {
		return nil, placementError(
			ErrTopologyUnsatisfiable,
			p.job,
			fmt.Sprintf("no placement satisfies %s at worker granularity", req),
		)
	}
	return nil, placementError(
		ErrInsufficientResources,
		p.job,
		"free GPUs are too fragmented to form the requested workers",
	)
}

func (p *planner) planSameRack(nodeFree map[string][]*GPU) (*Allocation, error) {
	rackIDs := make([]string, 0, len(p.topology.rackByID))
	for id := range p.topology.rackByID {
		rackIDs = append(rackIDs, id)
	}
	sort.Strings(rackIDs)

	var best *Allocation
	for _, rackID := range rackIDs {
		rack := p.topology.rackByID[rackID]
		rackNodeIDs := make([]string, 0, len(rack.Nodes))
		for ni := range rack.Nodes {
			rackNodeIDs = append(rackNodeIDs, rack.Nodes[ni].ID)
		}
		sort.Strings(rackNodeIDs)
		alloc := p.searchNodeDistribution(nodeFree, rackNodeIDs)
		if alloc != nil && (best == nil || betterAllocation(alloc, best)) {
			best = alloc
		}
	}
	return best, nil
}

func betterAllocation(a, b *Allocation) bool {
	if a.Score.betterThan(b.Score) {
		return true
	}
	if b.Score.betterThan(a.Score) {
		return false
	}
	return allocationKey(a) < allocationKey(b)
}

func allocationKey(a *Allocation) string {
	if a == nil {
		return ""
	}
	return strings.Join(a.GPUIDs, "\x00")
}

func (p *planner) eligibleFreeGPUs(node *Node) []*GPU {
	var free []*GPU
	for ni := range node.NUMAs {
		numa := &node.NUMAs[ni]
		for ii := range numa.Islands {
			island := &numa.Islands[ii]
			for gi := range island.GPUs {
				gpu := &island.GPUs[gi]
				if p.occupied != nil && p.occupied[gpu.ID] != "" {
					continue
				}
				if p.reserved != nil {
					if owner := p.reserved[gpu.ID]; owner != "" && owner != p.job.ID {
						continue
					}
				}
				if gpu.MemoryMiB < p.job.MinGPUMemoryMiB {
					continue
				}
				if !hasAllNICs(gpu.NICAffinity, p.job.RequiredNICs) {
					continue
				}
				free = append(free, gpu)
			}
		}
	}
	sort.Slice(free, func(i, j int) bool { return free[i].ID < free[j].ID })
	return free
}

func hasAllNICs(available, required []string) bool {
	if len(required) == 0 {
		return true
	}
	set := make(map[string]struct{}, len(available))
	for _, nic := range available {
		set[nic] = struct{}{}
	}
	for _, nic := range required {
		if _, ok := set[nic]; !ok {
			return false
		}
	}
	return true
}

func (p *planner) searchNodeDistribution(nodeFree map[string][]*GPU, nodeIDs []string) *Allocation {
	options := make(map[string]map[int]*nodePlan, len(nodeIDs))
	capacities := make([]int, len(nodeIDs))
	for i, nodeID := range nodeIDs {
		options[nodeID] = p.buildNodeOptions(p.topology.nodeByID[nodeID], nodeFree[nodeID])
		maxWorkers := 0
		for k := range options[nodeID] {
			if k > maxWorkers {
				maxWorkers = k
			}
		}
		capacities[i] = maxWorkers
	}

	needed := p.job.WorkerCount()
	suffixCapacity := make([]int, len(nodeIDs)+1)
	for i := len(nodeIDs) - 1; i >= 0; i-- {
		suffixCapacity[i] = suffixCapacity[i+1] + capacities[i]
	}
	if suffixCapacity[0] < needed {
		return nil
	}

	var best *Allocation
	var chosen []*nodePlan
	states := 0
	var walk func(idx, remaining int)
	walk = func(idx, remaining int) {
		if states >= maxNodeSearchStates {
			return
		}
		states++
		if remaining == 0 {
			alloc := p.materialize(chosen)
			if alloc != nil && (best == nil || betterAllocation(alloc, best)) {
				best = alloc
			}
			return
		}
		if idx >= len(nodeIDs) || suffixCapacity[idx] < remaining {
			return
		}

		maxHere := capacities[idx]
		if maxHere > remaining {
			maxHere = remaining
		}
		for k := maxHere; k >= 1; k-- {
			plan := options[nodeIDs[idx]][k]
			if plan == nil {
				continue
			}
			chosen = append(chosen, plan)
			walk(idx+1, remaining-k)
			chosen = chosen[:len(chosen)-1]
			if states >= maxNodeSearchStates {
				return
			}
		}
		walk(idx+1, remaining)
	}
	walk(0, needed)
	if best == nil {
		best = p.greedyNodeDistribution(options, nodeIDs, needed)
	}
	return best
}

func (p *planner) greedyNodeDistribution(
	options map[string]map[int]*nodePlan,
	nodeIDs []string,
	needed int,
) *Allocation {
	remaining := needed
	var chosen []*nodePlan
	for _, nodeID := range nodeIDs {
		if remaining == 0 {
			break
		}
		maxK := 0
		for k := range options[nodeID] {
			if k > maxK {
				maxK = k
			}
		}
		if maxK > remaining {
			maxK = remaining
		}
		for k := maxK; k >= 1; k-- {
			if plan := options[nodeID][k]; plan != nil {
				chosen = append(chosen, plan)
				remaining -= k
				break
			}
		}
	}
	if remaining != 0 {
		return nil
	}
	return p.materialize(chosen)
}

func (p *planner) buildNodeOptions(node *Node, free []*GPU) map[int]*nodePlan {
	if node == nil || len(free) < p.job.GPUsPerWorker {
		return nil
	}
	req := p.job.EffectiveTopology()

	domains := p.splitDomains(free, req)
	domainPlans := make([]map[int]*domainPlan, len(domains))
	for i, domain := range domains {
		domainPlans[i] = p.buildDomainPlans(domain, req)
	}

	out := make(map[int]*nodePlan)
	maxWorkers := 0
	for _, plans := range domainPlans {
		domainMax := 0
		for k := range plans {
			if k > domainMax {
				domainMax = k
			}
		}
		maxWorkers += domainMax
	}
	if maxWorkers > p.job.WorkerCount() {
		maxWorkers = p.job.WorkerCount()
	}

	for targetWorkers := 1; targetWorkers <= maxWorkers; targetWorkers++ {
		var chosen []*domainPlan
		var walk func(domainIdx, remaining int)
		walk = func(domainIdx, remaining int) {
			if remaining == 0 {
				plan := p.combineNodePlans(node, free, chosen)
				if plan == nil {
					return
				}
				k := len(plan.slots)
				existing := out[k]
				if existing == nil || nodePlanBetter(plan, existing) {
					out[k] = plan
				}
				return
			}
			if domainIdx >= len(domainPlans) {
				return
			}

			maxHere := remaining
			if maxHere > len(domainPlans[domainIdx]) {
				maxHere = len(domainPlans[domainIdx])
			}
			for q := maxHere; q >= 0; q-- {
				plan := domainPlans[domainIdx][q]
				if q > 0 && plan == nil {
					continue
				}
				if q > 0 {
					chosen = append(chosen, plan)
				}
				walk(domainIdx+1, remaining-q)
				if q > 0 {
					chosen = chosen[:len(chosen)-1]
				}
			}
		}
		walk(0, targetWorkers)
	}
	return out
}

func (p *planner) splitDomains(free []*GPU, req TopologyRequirement) [][]*GPU {
	if req != StrictNVLink && req != SameNUMA {
		return [][]*GPU{free}
	}
	groupKey := func(g *GPU) string {
		if req == StrictNVLink {
			return g.IslandID
		}
		return g.NUMAID
	}
	groups := make(map[string][]*GPU)
	for _, gpu := range free {
		key := groupKey(gpu)
		groups[key] = append(groups[key], gpu)
	}
	keys := make([]string, 0, len(groups))
	for key := range groups {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	out := make([][]*GPU, 0, len(keys))
	for _, key := range keys {
		sort.Slice(groups[key], func(i, j int) bool { return groups[key][i].ID < groups[key][j].ID })
		out = append(out, groups[key])
	}
	return out
}

func (p *planner) buildDomainPlans(free []*GPU, req TopologyRequirement) map[int]*domainPlan {
	out := make(map[int]*domainPlan)
	maxWorkers := len(free) / p.job.GPUsPerWorker
	for k := 1; k <= maxWorkers; k++ {
		plan := p.domainPlanFor(free, k, req)
		if plan != nil {
			out[k] = plan
		}
	}
	return out
}

func (p *planner) domainPlanFor(free []*GPU, workers int, req TopologyRequirement) *domainPlan {
	if workers <= 0 || workers*p.job.GPUsPerWorker > len(free) {
		return nil
	}
	if workers*p.job.GPUsPerWorker == len(free) {
		slots := p.partitionAll(free, workers, req)
		if slots == nil {
			return nil
		}
		return p.makeDomainPlan(slots, len(free))
	}

	candidates := p.workerCandidates(free, req)
	slots := p.selectDisjointSlots(candidates, workers, free)
	if slots == nil {
		return nil
	}
	return p.makeDomainPlan(slots, len(free))
}

func (p *planner) makeDomainPlan(slots []workerSlot, totalFree int) *domainPlan {
	if len(slots) == 0 {
		return nil
	}
	var ids []string
	cost := int64(0)
	for _, slot := range slots {
		cost += slot.cost
		for _, gpu := range slot.gpus {
			ids = append(ids, gpu.ID)
		}
	}
	sort.Strings(ids)
	return &domainPlan{
		slots:    slots,
		cost:     cost,
		selected: ids,
		residual: totalFree - len(ids),
		key:      strings.Join(ids, "\x00"),
	}
}

func (p *planner) partitionAll(free []*GPU, workers int, req TopologyRequirement) []workerSlot {
	remaining := append([]*GPU(nil), free...)
	sort.Slice(remaining, func(i, j int) bool {
		return localityKey(remaining[i]) < localityKey(remaining[j])
	})
	slots := make([]workerSlot, 0, workers)
	for w := 0; w < workers; w++ {
		if len(remaining) < p.job.GPUsPerWorker {
			return nil
		}
		best := p.bestWorkerSlot(remaining, req)
		if best == nil {
			return nil
		}
		slots = append(slots, *best)
		removeIDs := make(map[string]struct{}, len(best.gpus))
		for _, gpu := range best.gpus {
			removeIDs[gpu.ID] = struct{}{}
		}
		next := remaining[:0]
		for _, gpu := range remaining {
			if _, ok := removeIDs[gpu.ID]; !ok {
				next = append(next, gpu)
			}
		}
		remaining = next
	}
	return slots
}

func (p *planner) bestWorkerSlot(free []*GPU, req TopologyRequirement) *workerSlot {
	if len(free) < p.job.GPUsPerWorker {
		return nil
	}
	if len(free) == p.job.GPUsPerWorker {
		return p.makeSlot(free)
	}
	candidates := p.workerCandidates(free, req)
	if len(candidates) == 0 {
		return nil
	}
	return &candidates[0]
}

func (p *planner) selectDisjointSlots(candidates []workerSlot, workers int, free []*GPU) []workerSlot {
	if workers <= 0 {
		return []workerSlot{}
	}
	if workers == 1 {
		if len(candidates) == 0 {
			return nil
		}
		return []workerSlot{candidates[0]}
	}

	greedy := greedilySelectSlots(candidates, workers)
	if greedy == nil {
		return nil
	}
	best := greedy
	bestCost := slotsCost(greedy)
	bestKey := slotsKey(greedy)

	prefix := len(candidates)
	if prefix > maxPackingCandidates {
		prefix = maxPackingCandidates
	}
	used := make(map[string]struct{}, workers*p.job.GPUsPerWorker)
	current := make([]workerSlot, 0, workers)
	states := 0
	var dfs func(idx int, remaining int, cost int64)
	dfs = func(idx int, remaining int, cost int64) {
		if states >= maxSlotPackingStates {
			return
		}
		states++
		if remaining == 0 {
			key := slotsKey(current)
			if cost < bestCost || (cost == bestCost && key < bestKey) {
				bestCost = cost
				bestKey = key
				best = append([]workerSlot(nil), current...)
			}
			return
		}
		if idx >= prefix || len(candidates)-idx < remaining {
			return
		}
		if cost >= bestCost {
			return
		}

		candidate := candidates[idx]
		if !slotConflicts(candidate, used) {
			for _, gpu := range candidate.gpus {
				used[gpu.ID] = struct{}{}
			}
			current = append(current, candidate)
			dfs(idx+1, remaining-1, cost+candidate.cost)
			current = current[:len(current)-1]
			for _, gpu := range candidate.gpus {
				delete(used, gpu.ID)
			}
		}
		dfs(idx+1, remaining, cost)
	}
	dfs(0, workers, 0)
	return append([]workerSlot(nil), best...)
}

func greedilySelectSlots(candidates []workerSlot, workers int) []workerSlot {
	used := make(map[string]struct{}, workers*8)
	out := make([]workerSlot, 0, workers)
	for _, candidate := range candidates {
		if slotConflicts(candidate, used) {
			continue
		}
		out = append(out, candidate)
		for _, gpu := range candidate.gpus {
			used[gpu.ID] = struct{}{}
		}
		if len(out) == workers {
			return out
		}
	}
	return nil
}

func slotConflicts(slot workerSlot, used map[string]struct{}) bool {
	for _, gpu := range slot.gpus {
		if _, ok := used[gpu.ID]; ok {
			return true
		}
	}
	return false
}

func slotsCost(slots []workerSlot) int64 {
	var total int64
	for _, slot := range slots {
		total += slot.cost
	}
	return total
}

func slotsKey(slots []workerSlot) string {
	var ids []string
	for _, slot := range slots {
		for _, gpu := range slot.gpus {
			ids = append(ids, gpu.ID)
		}
	}
	sort.Strings(ids)
	return strings.Join(ids, "\x00")
}

func (p *planner) combineNodePlans(node *Node, free []*GPU, chosen []*domainPlan) *nodePlan {
	var slots []workerSlot
	var ids []string
	var gpus []*GPU
	selectedSet := make(map[string]struct{})
	for _, plan := range chosen {
		for _, slot := range plan.slots {
			for _, gpu := range slot.gpus {
				if _, exists := selectedSet[gpu.ID]; exists {
					return nil
				}
				selectedSet[gpu.ID] = struct{}{}
				gpus = append(gpus, gpu)
			}
			slots = append(slots, slot)
		}
		ids = append(ids, plan.selected...)
	}
	if len(slots) == 0 {
		return nil
	}
	sort.Strings(ids)
	residual := len(free) - len(ids)
	fragmented := 0
	if residual > 0 {
		fragmented = 1
	}
	var cost int64
	for i := 0; i < len(gpus); i++ {
		for j := i + 1; j < len(gpus); j++ {
			link, err := p.topology.LinkCost(gpus[i].ID, gpus[j].ID)
			if err != nil {
				return nil
			}
			cost += link
		}
	}
	return &nodePlan{
		node:       node,
		slots:      slots,
		cost:       cost,
		selected:   ids,
		residual:   residual,
		fragmented: fragmented,
		key:        strings.Join(ids, "\x00"),
	}
}

func nodePlanBetter(a, b *nodePlan) bool {
	if a == nil {
		return false
	}
	if b == nil {
		return true
	}
	if a.cost != b.cost {
		return a.cost < b.cost
	}
	if len(a.slots) != len(b.slots) {
		return len(a.slots) > len(b.slots)
	}
	if a.residual != b.residual {
		return a.residual < b.residual
	}
	if a.fragmented != b.fragmented {
		return a.fragmented < b.fragmented
	}
	return a.key < b.key
}

func (p *planner) workerCandidates(free []*GPU, req TopologyRequirement) []workerSlot {
	if len(free) < p.job.GPUsPerWorker {
		return nil
	}
	ordered := append([]*GPU(nil), free...)
	sort.Slice(ordered, func(i, j int) bool {
		return localityKey(ordered[i]) < localityKey(ordered[j])
	})

	var slots []workerSlot
	slotSeen := make(map[string]struct{})
	appendSlot := func(gpus []*GPU) {
		slot := p.makeSlot(gpus)
		if slot == nil {
			return
		}
		if _, exists := slotSeen[slot.key]; exists {
			return
		}
		slotSeen[slot.key] = struct{}{}
		slots = append(slots, *slot)
	}

	indexes := make([]int, p.job.GPUsPerWorker)
	var generate func(start, depth int) bool
	generate = func(start, depth int) bool {
		if depth == p.job.GPUsPerWorker {
			group := make([]*GPU, p.job.GPUsPerWorker)
			for i, idx := range indexes {
				group[i] = ordered[idx]
			}
			if p.slotSatisfiesTopology(group, req) {
				appendSlot(group)
			}
			return len(slots) >= maxSlotCandidates
		}
		for i := start; i <= len(ordered)-(p.job.GPUsPerWorker-depth); i++ {
			indexes[depth] = i
			if generate(i+1, depth+1) {
				return true
			}
		}
		return false
	}
	_ = generate(0, 0)

	if len(slots) >= maxSlotCandidates {
		// Early lexicographic enumeration is locality ordered, but add whole
		// islands/NUMAs and contiguous windows so unusual CPU/GPU capacities
		// still have viable candidates.
		for i := 0; i+p.job.GPUsPerWorker <= len(ordered); i++ {
			group := append([]*GPU(nil), ordered[i:i+p.job.GPUsPerWorker]...)
			if p.slotSatisfiesTopology(group, req) {
				appendSlot(group)
			}
		}
	}

	sort.Slice(slots, func(i, j int) bool {
		if slots[i].cost != slots[j].cost {
			return slots[i].cost < slots[j].cost
		}
		return slots[i].key < slots[j].key
	})
	return slots
}

func (p *planner) makeSlot(gpus []*GPU) *workerSlot {
	if len(gpus) != p.job.GPUsPerWorker {
		return nil
	}
	ids := make([]string, 0, len(gpus))
	nodes := make(map[string]struct{})
	for _, gpu := range gpus {
		ids = append(ids, gpu.ID)
		nodes[gpu.NodeID] = struct{}{}
	}
	if len(nodes) != 1 {
		return nil
	}
	sort.Strings(ids)
	var cost int64
	for i := 0; i < len(gpus); i++ {
		for j := i + 1; j < len(gpus); j++ {
			link, err := p.topology.LinkCost(gpus[i].ID, gpus[j].ID)
			if err != nil {
				return nil
			}
			cost += link
		}
	}
	return &workerSlot{
		gpus: append([]*GPU(nil), gpus...),
		cost: cost,
		key:  strings.Join(ids, "\x00"),
	}
}

func (p *planner) slotSatisfiesTopology(gpus []*GPU, req TopologyRequirement) bool {
	if len(gpus) == 0 {
		return false
	}
	switch req {
	case StrictNVLink:
		island := gpus[0].IslandID
		for _, gpu := range gpus[1:] {
			if gpu.IslandID != island {
				return false
			}
		}
	case SameNUMA:
		numa := gpus[0].NUMAID
		for _, gpu := range gpus[1:] {
			if gpu.NUMAID != numa {
				return false
			}
		}
	}
	return true
}

func localityKey(gpu *GPU) string {
	if gpu == nil {
		return ""
	}
	return gpu.IslandID + "\x00" + gpu.NUMAID + "\x00" + gpu.NodeID + "\x00" + gpu.ID
}

func (p *planner) materialize(plans []*nodePlan) *Allocation {
	if len(plans) == 0 {
		return nil
	}
	var workers []WorkerPlacement
	var allIDs []string
	nodeSet := make(map[string]struct{})
	rackSet := make(map[string]struct{})
	for _, plan := range plans {
		for _, slot := range plan.slots {
			ids := make([]string, 0, len(slot.gpus))
			numaSet := make(map[string]struct{})
			islandSet := make(map[string]struct{})
			for _, gpu := range slot.gpus {
				ids = append(ids, gpu.ID)
				numaSet[gpu.NUMAID] = struct{}{}
				islandSet[gpu.IslandID] = struct{}{}
			}
			sort.Strings(ids)
			workers = append(workers, WorkerPlacement{
				JobID:     p.job.ID,
				NodeID:    plan.node.ID,
				RackID:    plan.node.RackID,
				NUMAIDs:   sortedKeys(numaSet),
				IslandIDs: sortedKeys(islandSet),
				GPUIDs:    ids,
			})
			allIDs = append(allIDs, ids...)
			nodeSet[plan.node.ID] = struct{}{}
			rackSet[plan.node.RackID] = struct{}{}
		}
	}
	if len(workers) != p.job.WorkerCount() || len(allIDs) != p.job.TotalGPUs {
		return nil
	}
	sort.Slice(workers, func(i, j int) bool {
		if workers[i].NodeID != workers[j].NodeID {
			return workers[i].NodeID < workers[j].NodeID
		}
		return strings.Join(workers[i].GPUIDs, "\x00") < strings.Join(workers[j].GPUIDs, "\x00")
	})
	for i := range workers {
		workers[i].WorkerIndex = i
	}
	sort.Strings(allIDs)

	score := p.scoreAllocation(allIDs, nodeSet)
	return &Allocation{
		JobID:     p.job.ID,
		Workers:   workers,
		GPUIDs:    allIDs,
		NodeIDs:   sortedKeys(nodeSet),
		RackIDs:   sortedKeys(rackSet),
		Score:     score,
		CreatedAt: time.Now(),
	}
}

func (p *planner) scoreAllocation(gpuIDs []string, nodeSet map[string]struct{}) PlacementScore {
	score := PlacementScore{
		NodesUsed: len(nodeSet),
		RacksUsed: len(uniqueRacks(p.topology, nodeSet)),
	}
	for i := 0; i < len(gpuIDs); i++ {
		for j := i + 1; j < len(gpuIDs); j++ {
			cost, err := p.topology.LinkCost(gpuIDs[i], gpuIDs[j])
			if err == nil {
				score.CommunicationCost += cost
			}
		}
	}

	allocatedOnNode := make(map[string]int)
	for _, gpuID := range gpuIDs {
		gpu := p.topology.gpuByID[gpuID]
		if gpu != nil {
			allocatedOnNode[gpu.NodeID]++
		}
	}
	for nodeID := range nodeSet {
		node := p.topology.nodeByID[nodeID]
		if node == nil {
			continue
		}
		occupiedOnNode := 0
		totalOnNode := 0
		for ni := range node.NUMAs {
			for ii := range node.NUMAs[ni].Islands {
				for gi := range node.NUMAs[ni].Islands[ii].GPUs {
					gpu := &node.NUMAs[ni].Islands[ii].GPUs[gi]
					totalOnNode++
					if p.occupied != nil && p.occupied[gpu.ID] != "" {
						occupiedOnNode++
					}
				}
			}
		}
		freeAfter := totalOnNode - occupiedOnNode - allocatedOnNode[nodeID]
		if freeAfter > 0 {
			score.FragmentedNodes++
			score.ResidualGPUs += freeAfter
		}
	}
	nodeIDs := sortedKeys(nodeSet)
	for i := 0; i < len(nodeIDs); i++ {
		for j := i + 1; j < len(nodeIDs); j++ {
			hops, err := p.topology.SwitchHops(nodeIDs[i], nodeIDs[j])
			if err == nil && hops > score.MaxSwitchHops {
				score.MaxSwitchHops = hops
			}
		}
	}
	return score
}

func uniqueRacks(topology *Topology, nodes map[string]struct{}) map[string]struct{} {
	out := make(map[string]struct{})
	for nodeID := range nodes {
		if node := topology.nodeByID[nodeID]; node != nil {
			out[node.RackID] = struct{}{}
		}
	}
	return out
}

func sortedKeys(set map[string]struct{}) []string {
	keys := make([]string, 0, len(set))
	for key := range set {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	return keys
}
