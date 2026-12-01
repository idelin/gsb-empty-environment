package scheduler

import (
	"errors"
	"fmt"
	"sort"
)

var (
	// ErrNoFeasibleNodes means Filter found no usable node.
	ErrNoFeasibleNodes = errors.New("scheduler: no feasible nodes")
	// ErrPreemptionNotPossible means no legal victim set could make a node fit.
	ErrPreemptionNotPossible = errors.New("scheduler: preemption cannot satisfy all constraints")
	// ErrPodAlreadyFeasible means Preempt was called although Filter succeeded.
	ErrPodAlreadyFeasible = errors.New("scheduler: pod already has a feasible node")
	// ErrInvalidInput identifies malformed snapshots or pods.
	ErrInvalidInput = errors.New("scheduler: invalid input")
	// ErrNodeNotFound identifies an unknown node name.
	ErrNodeNotFound = errors.New("scheduler: node not found")
	// ErrPreemptionSearchLimit indicates that the exact subset search hit its
	// configured evaluation budget.
	ErrPreemptionSearchLimit = errors.New("scheduler: preemption search limit exceeded")
)

// PreemptionPlan is the minimum-cost victim set found for one target node.
type PreemptionPlan struct {
	Node        string
	Victims     []*Pod
	Cost        int64
	Evaluations int
}

// VictimKeys returns the selected pod keys in lexical order.
func (p *PreemptionPlan) VictimKeys() []string {
	if p == nil {
		return nil
	}
	keys := make([]string, 0, len(p.Victims))
	for _, victim := range p.Victims {
		keys = append(keys, victim.Key())
	}
	sort.Strings(keys)
	return keys
}

// ScheduleResult describes a successful scheduling decision. Snapshot is a new
// snapshot with the pod bound and, when applicable, victims removed. The input
// snapshot is never modified.
type ScheduleResult struct {
	Pod        *Pod
	Node       string
	Score      int64
	Scores     []NodeScore
	Preemption *PreemptionPlan
	Snapshot   *Snapshot
}

// NoFeasibleNodesError includes filter and preemption diagnostics.
type NoFeasibleNodesError struct {
	Rejected      map[string][]string
	PreemptionErr error
}

func (e *NoFeasibleNodesError) Error() string {
	if e == nil {
		return ErrNoFeasibleNodes.Error()
	}
	if e.PreemptionErr != nil {
		return fmt.Sprintf("%s: %v", ErrNoFeasibleNodes, e.PreemptionErr)
	}
	return ErrNoFeasibleNodes.Error()
}

// Unwrap allows errors.Is to match both ErrNoFeasibleNodes and the underlying
// preemption error.
func (e *NoFeasibleNodesError) Unwrap() []error {
	if e != nil && e.PreemptionErr != nil {
		return []error{ErrNoFeasibleNodes, e.PreemptionErr}
	}
	return []error{ErrNoFeasibleNodes}
}

// Schedule runs Filter, Score, and, only when necessary, Preemption.
func (f *Framework) Schedule(snapshot *Snapshot, pod *Pod) (*ScheduleResult, error) {
	f = f.orDefault()
	if err := validateScheduleInput(snapshot, pod); err != nil {
		return nil, err
	}

	filtered := f.filterResult(snapshot, pod)
	if filtered.Valid() {
		scores, err := f.ScoreNodes(snapshot, pod, filtered.Feasible)
		if err != nil {
			return nil, err
		}
		if len(scores) == 0 {
			return nil, fmt.Errorf("%w: scoring produced no candidates", ErrNoFeasibleNodes)
		}
		bound, err := bindOnSnapshot(snapshot, pod, scores[0].Node)
		if err != nil {
			return nil, err
		}
		return &ScheduleResult{
			Pod:      resultPod(pod, scores[0].Node),
			Node:     scores[0].Node,
			Score:    scores[0].Score,
			Scores:   scores,
			Snapshot: bound,
		}, nil
	}

	plan, err := f.preempt(snapshot, pod)
	if err != nil {
		return nil, &NoFeasibleNodesError{
			Rejected:      filtered.Rejected,
			PreemptionErr: err,
		}
	}
	final, err := applyPreemption(snapshot, pod, plan)
	if err != nil {
		return nil, err
	}
	score, err := f.ScoreNode(final, resultPod(pod, plan.Node), plan.Node)
	if err != nil {
		return nil, err
	}
	return &ScheduleResult{
		Pod:        resultPod(pod, plan.Node),
		Node:       plan.Node,
		Score:      score.Score,
		Scores:     []NodeScore{score},
		Preemption: plan,
		Snapshot:   final,
	}, nil
}

// SchedulePod is an alias for Schedule.
func (f *Framework) SchedulePod(snapshot *Snapshot, pod *Pod) (*ScheduleResult, error) {
	return f.Schedule(snapshot, pod)
}

func validateScheduleInput(snapshot *Snapshot, pod *Pod) error {
	if snapshot == nil {
		return fmt.Errorf("%w: nil snapshot", ErrInvalidInput)
	}
	if pod == nil {
		return fmt.Errorf("%w: nil pod", ErrInvalidInput)
	}
	if pod.Key() == "" {
		return fmt.Errorf("%w: pod must have a non-empty UID or name", ErrInvalidInput)
	}
	return nil
}

func resultPod(pod *Pod, nodeName string) *Pod {
	out := pod.Clone()
	out.NodeName = nodeName
	return out
}

func bindOnSnapshot(snapshot *Snapshot, pod *Pod, nodeName string) (*Snapshot, error) {
	txn := snapshot.Txn()
	if _, exists := txn.viewPod(pod.Key()); exists {
		if err := txn.Evict(pod.Key()); err != nil {
			return nil, err
		}
	}
	if err := txn.Bind(resultPod(pod, nodeName)); err != nil {
		return nil, err
	}
	return txn.Commit(), nil
}

func applyPreemption(snapshot *Snapshot, pod *Pod, plan *PreemptionPlan) (*Snapshot, error) {
	if plan == nil {
		return nil, fmt.Errorf("%w: nil preemption plan", ErrInvalidInput)
	}
	txn := snapshot.Txn()
	if _, exists := txn.viewPod(pod.Key()); exists {
		if err := txn.Evict(pod.Key()); err != nil {
			return nil, err
		}
	}
	for _, victim := range plan.Victims {
		if err := txn.Evict(victim.Key()); err != nil {
			return nil, err
		}
	}
	if err := txn.Bind(resultPod(pod, plan.Node)); err != nil {
		return nil, err
	}
	return txn.Commit(), nil
}

// Preempt returns the best minimum-cost plan across all candidate nodes. It is
// an error to call Preempt when Filter already has a feasible node.
func (f *Framework) Preempt(snapshot *Snapshot, pod *Pod) (*PreemptionPlan, error) {
	f = f.orDefault()
	if err := validateScheduleInput(snapshot, pod); err != nil {
		return nil, err
	}
	filtered := f.filterResult(snapshot, pod)
	if filtered.Valid() {
		return nil, ErrPodAlreadyFeasible
	}
	return f.preempt(snapshot, pod)
}

// FindPreemption is an alias for Preempt.
func (f *Framework) FindPreemption(snapshot *Snapshot, pod *Pod) (*PreemptionPlan, error) {
	return f.Preempt(snapshot, pod)
}

// PreemptionPlans returns the minimum-cost plan for every candidate node,
// sorted by cost and then node name. Nodes with no legal victim set are
// omitted.
func (f *Framework) PreemptionPlans(snapshot *Snapshot, pod *Pod) ([]PreemptionPlan, error) {
	f = f.orDefault()
	if err := validateScheduleInput(snapshot, pod); err != nil {
		return nil, err
	}
	filtered := f.filterResult(snapshot, pod)
	if filtered.Valid() {
		return nil, ErrPodAlreadyFeasible
	}
	budget := f.preemptionSearchLimit
	plans := make([]PreemptionPlan, 0)
	for _, nodeName := range snapshot.nodeNames {
		if len(staticPreemptionFailures(pod, snapshot, nodeName)) != 0 {
			continue
		}
		plan, evaluations, err := f.findPlanForNode(snapshot, pod, nodeName, budget)
		if err != nil {
			return nil, err
		}
		budget -= evaluations
		if plan != nil {
			plans = append(plans, *plan)
		}
	}
	sortPreemptionPlans(plans)
	return plans, nil
}

func (f *Framework) preempt(snapshot *Snapshot, pod *Pod) (*PreemptionPlan, error) {
	budget := f.preemptionSearchLimit
	plans := make([]PreemptionPlan, 0)
	for _, nodeName := range snapshot.nodeNames {
		if len(staticPreemptionFailures(pod, snapshot, nodeName)) != 0 {
			continue
		}
		plan, evaluations, err := f.findPlanForNode(snapshot, pod, nodeName, budget)
		if err != nil {
			return nil, err
		}
		budget -= evaluations
		if plan != nil {
			plans = append(plans, *plan)
		}
	}
	if len(plans) == 0 {
		return nil, ErrPreemptionNotPossible
	}
	sortPreemptionPlans(plans)
	return &plans[0], nil
}

func sortPreemptionPlans(plans []PreemptionPlan) {
	sort.SliceStable(plans, func(i, j int) bool {
		if plans[i].Cost != plans[j].Cost {
			return plans[i].Cost < plans[j].Cost
		}
		left := plans[i].VictimKeys()
		right := plans[j].VictimKeys()
		limit := len(left)
		if len(right) < limit {
			limit = len(right)
		}
		for index := 0; index < limit; index++ {
			if left[index] != right[index] {
				return left[index] < right[index]
			}
		}
		if len(left) != len(right) {
			return len(left) < len(right)
		}
		return plans[i].Node < plans[j].Node
	})
}

func staticPreemptionFailures(pod *Pod, snapshot *Snapshot, nodeName string) []string {
	node, ok := snapshot.viewNode(nodeName)
	if !ok {
		return []string{fmt.Sprintf("node %q does not exist", nodeName)}
	}
	reasons := make([]string, 0)
	if node.Unschedulable {
		reasons = append(reasons, "node is unschedulable")
	}
	if reason := nodeSelectorFailure(pod, node); reason != "" {
		reasons = append(reasons, reason)
	}
	if reason := nodeAffinityFailure(pod, node); reason != "" {
		reasons = append(reasons, reason)
	}
	if reason := taintFailure(pod, node); reason != "" {
		reasons = append(reasons, reason)
	}
	return reasons
}

func (f *Framework) findPlanForNode(snapshot *Snapshot, pod *Pod, nodeName string, budget int) (*PreemptionPlan, int, error) {
	victims := collectVictimUniverse(snapshot, pod, nodeName)
	if len(victims) == 0 {
		if len(preemptionSubsetFailures(snapshot, pod, nodeName, nil)) == 0 {
			return &PreemptionPlan{Node: nodeName, Cost: 0, Evaluations: 1}, 1, nil
		}
		return nil, 0, nil
	}
	sort.Slice(victims, func(i, j int) bool { return victims[i].Key() < victims[j].Key() })
	costs := make(map[string]int64, len(victims))
	for _, victim := range victims {
		costs[victim.Key()] = victimCost(victim)
	}

	evaluations := 0
	for size := 0; size <= len(victims); size++ {
		var best *PreemptionPlan
		indices := make([]int, size)
		var visit func(start, depth int) error
		visit = func(start, depth int) error {
			if evaluations >= budget {
				return ErrPreemptionSearchLimit
			}
			if depth == size {
				selected := make([]*Pod, 0, size)
				evicted := make(map[string]bool, size)
				var cost int64
				for _, index := range indices {
					victim := victims[index]
					selected = append(selected, victim)
					evicted[victim.Key()] = true
					cost += costs[victim.Key()]
				}
				evaluations++
				if len(pdbViolations(snapshot, evicted)) != 0 {
					return nil
				}
				if len(preemptionSubsetFailures(snapshot, pod, nodeName, selected)) != 0 {
					return nil
				}
				if best == nil || cost < best.Cost {
					best = &PreemptionPlan{Node: nodeName, Victims: clonePodSlice(selected), Cost: cost}
				}
				return nil
			}
			for index := start; index <= len(victims)-(size-depth); index++ {
				indices[depth] = index
				if err := visit(index+1, depth+1); err != nil {
					return err
				}
			}
			return nil
		}
		if err := visit(0, 0); err != nil {
			return nil, evaluations, err
		}
		if best != nil {
			best.Evaluations = evaluations
			return best, evaluations, nil
		}
	}
	return nil, evaluations, nil
}

func clonePodSlice(pods []*Pod) []*Pod {
	out := make([]*Pod, 0, len(pods))
	for _, pod := range pods {
		out = append(out, pod.Clone())
	}
	return out
}

func victimCost(pod *Pod) int64 {
	// Priority is int32, so this weight makes victim cardinality the primary
	// objective and priority the secondary objective for any valid input.
	const countWeight int64 = 1 << 40
	priorityPenalty := int64(1000) + int64(pod.Priority)
	if priorityPenalty < 0 {
		priorityPenalty = 0
	}
	return countWeight + priorityPenalty
}

func collectVictimUniverse(snapshot *Snapshot, target *Pod, nodeName string) []*Pod {
	candidateDomainNode, _ := snapshot.viewNode(nodeName)
	victims := make([]*Pod, 0)
	for _, pod := range boundPods(snapshot) {
		if pod.Key() == target.Key() || pod.Priority >= target.Priority {
			continue
		}
		if pod.NodeName == nodeName || blocksPlacement(snapshot, target, candidateDomainNode, pod) {
			victims = append(victims, pod)
		}
	}
	return victims
}

func blocksPlacement(snapshot *Snapshot, target *Pod, candidateNode *Node, existing *Pod) bool {
	if existing == nil || existing.NodeName == "" || candidateNode == nil {
		return false
	}
	if target.Affinity != nil && target.Affinity.PodAntiAffinity != nil {
		for _, term := range target.Affinity.PodAntiAffinity.Required {
			if sameTopologyDomain(snapshot, candidateNode, existing, term.TopologyKey) &&
				termMatchesPod(snapshot, target.Namespace, term, existing) {
				return true
			}
		}
	}
	for _, constraint := range target.TopologySpreadConstraints {
		action := constraint.WhenUnsatisfiable
		if action == "" {
			action = DoNotSchedule
		}
		if action != DoNotSchedule || !constraint.LabelSelector.Matches(existing.Labels) {
			continue
		}
		// Matching pods in every domain can matter when the subset search is
		// allowed to reduce an existing maximum skew.
		return true
	}
	if existing.Affinity != nil && existing.Affinity.PodAntiAffinity != nil {
		targetWithNode := target.Clone()
		targetWithNode.NodeName = candidateNode.Name
		for _, term := range existing.Affinity.PodAntiAffinity.Required {
			if sameTopologyDomain(snapshot, candidateNode, existing, term.TopologyKey) &&
				termMatchesPod(snapshot, existing.Namespace, term, targetWithNode) {
				return true
			}
		}
	}
	return false
}

func sameTopologyDomain(snapshot *Snapshot, candidate *Node, existing *Pod, topologyKey string) bool {
	if candidate == nil || existing == nil || topologyKey == "" {
		return false
	}
	existingNode, ok := snapshot.viewNode(existing.NodeName)
	if !ok {
		return false
	}
	candidateDomain, okCandidate := candidate.Labels[topologyKey]
	existingDomain, okExisting := existingNode.Labels[topologyKey]
	return okCandidate && okExisting && candidateDomain != "" && candidateDomain == existingDomain
}

func preemptionSubsetFailures(snapshot *Snapshot, target *Pod, nodeName string, victims []*Pod) []string {
	txn := snapshot.Txn()
	if _, exists := txn.viewPod(target.Key()); exists {
		if err := txn.Evict(target.Key()); err != nil {
			return []string{err.Error()}
		}
	}
	for _, victim := range victims {
		if err := txn.Evict(victim.Key()); err != nil {
			return []string{err.Error()}
		}
	}
	if err := txn.Bind(resultPod(target, nodeName)); err != nil {
		return []string{err.Error()}
	}
	return evaluateBoundPlacement(txn, resultPod(target, nodeName), nodeName)
}

func pdbViolations(snapshot *Snapshot, evicted map[string]bool) []string {
	if snapshot == nil || len(evicted) == 0 {
		return nil
	}
	reasons := make([]string, 0)
	for _, budget := range snapshot.viewPDBs() {
		total := 0
		available := 0
		affected := false
		for _, pod := range boundPods(snapshot) {
			if pod.Namespace != budget.Namespace || !budget.Selector.Matches(pod.Labels) {
				continue
			}
			total++
			if evicted[pod.Key()] {
				affected = true
			} else {
				available++
			}
		}
		if !affected {
			continue
		}
		required := budget.RequiredAvailable(total)
		if available < required {
			name := budget.Name
			if name == "" {
				name = "unnamed"
			}
			reasons = append(reasons, fmt.Sprintf("pod disruption budget %s/%s requires %d available, would have %d", budget.Namespace, name, required, available))
		}
	}
	sort.Strings(reasons)
	return reasons
}
