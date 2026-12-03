package descheduler

import (
	"fmt"
	"math"
	"sort"
	"strings"
)

type nodeState struct {
	node         Node
	labels       map[string]string
	capacity     Resources
	pods         []*podState
	reservations Resources
}

type podState struct {
	pod      Pod
	id       string
	node     *nodeState
	selected bool
}

type engine struct {
	cfg                 Config
	order               []Strategy
	nodes               map[string]*nodeState
	nodeList            []*nodeState
	pods                []*podState
	topologyConstraints []TopologySpreadConstraint

	byNode map[string]int
	byNS   map[string]int
	total  int

	budgets []*budgetState
	result  Result

	low  ResourceThresholds
	high ResourceThresholds

	cooldownBlocked func(*podState) bool
	blockedSeen     map[string]struct{}
}

func newEngine(cluster Cluster, config Config, cooldownBlocked func(*podState) bool) *engine {
	engine := &engine{
		cfg:    config,
		nodes:  make(map[string]*nodeState, len(cluster.Nodes)),
		byNode: make(map[string]int),
		byNS:   make(map[string]int),
		topologyConstraints: append(
			append([]TopologySpreadConstraint(nil), cluster.TopologyConstraints...),
			cluster.TopologySpreadConstraints...,
		),
		cooldownBlocked: cooldownBlocked,
		blockedSeen:     make(map[string]struct{}),
	}

	for _, node := range cluster.Nodes {
		state := &nodeState{
			node:     node,
			labels:   cloneStrings(node.Labels),
			capacity: node.resourceCapacity(),
		}
		engine.nodes[node.Name] = state
		engine.nodeList = append(engine.nodeList, state)
	}

	for index := range cluster.Pods {
		pod := cluster.Pods[index]
		state := &podState{
			pod:  pod,
			id:   pod.identity(),
			node: engine.nodes[pod.NodeName],
		}
		engine.pods = append(engine.pods, state)
		if state.node != nil {
			state.node.pods = append(state.node.pods, state)
		}
	}

	engine.budgets = buildBudgetStates(cluster, engine.pods)
	engine.low, engine.high = effectiveThresholds(effectiveLowNodeConfig(config))
	engine.order = strategyOrder(config)
	return engine
}

func strategyOrder(config Config) []Strategy {
	if len(config.StrategyOrder) > 0 {
		return append([]Strategy(nil), config.StrategyOrder...)
	}
	return []Strategy{
		StrategyNodeTaints,
		StrategyTopologySpread,
		StrategyLowNodeUtilization,
	}
}

func strategyEnabled(config Config, strategy Strategy) bool {
	if strategyInOrder(config, strategy) {
		return true
	}
	switch strategy {
	case StrategyLowNodeUtilization:
		return config.LowNodeUtilization.Enabled
	case StrategyNodeTaints:
		return config.NodeTaints.Enabled || config.RemovePodsViolatingNodeTaints
	case StrategyTopologySpread:
		return config.TopologySpread.Enabled || config.RemovePodsViolatingTopologySpreadConstraint
	default:
		return false
	}
}

func (e *engine) usage(node *nodeState) Resources {
	used := e.liveUsage(node)
	used = used.Add(node.reservations)
	return used
}

// liveUsage is the projected usage before accounting for pods that earlier
// strategies intend to move onto this node. Source selection uses liveUsage
// so that reservations for destination nodes cannot create a false cascade
// where LowNodeUtilization moves existing pods away from a destination.
func (e *engine) liveUsage(node *nodeState) Resources {
	used := node.node.Reserved
	for _, pod := range node.pods {
		if pod.selected {
			continue
		}
		used.CPU += pod.pod.Requests.CPU
		used.Memory += pod.pod.Requests.Memory
		used.Pods++
	}
	return used
}

func ratio(used, capacity float64) float64 {
	if capacity <= 0 {
		return 0
	}
	return used / capacity
}

func (e *engine) dimensionEnabled(capacity float64, low float64) bool {
	return capacity > 0 && low > 0
}

func (e *engine) isUnderLow(node *nodeState) bool {
	used := e.usage(node)
	enabled := false
	if e.dimensionEnabled(node.capacity.CPU, e.low.CPU) {
		enabled = true
		if ratio(used.CPU, node.capacity.CPU) >= e.low.CPU {
			return false
		}
	}
	if e.dimensionEnabled(node.capacity.Memory, e.low.Memory) {
		enabled = true
		if ratio(used.Memory, node.capacity.Memory) >= e.low.Memory {
			return false
		}
	}
	if e.dimensionEnabled(float64(node.capacity.Pods), e.low.Pods) {
		enabled = true
		if ratio(float64(used.Pods), float64(node.capacity.Pods)) >= e.low.Pods {
			return false
		}
	}
	return enabled
}

func (e *engine) isOverHigh(node *nodeState) bool {
	used := e.liveUsage(node)
	if e.dimensionEnabled(node.capacity.CPU, e.low.CPU) &&
		ratio(used.CPU, node.capacity.CPU) > e.high.CPU {
		return true
	}
	if e.dimensionEnabled(node.capacity.Memory, e.low.Memory) &&
		ratio(used.Memory, node.capacity.Memory) > e.high.Memory {
		return true
	}
	if e.dimensionEnabled(float64(node.capacity.Pods), e.low.Pods) &&
		ratio(float64(used.Pods), float64(node.capacity.Pods)) > e.high.Pods {
		return true
	}
	return false
}

func (e *engine) overloadScore(node *nodeState) float64 {
	used := e.liveUsage(node)
	score := 0.0
	if e.dimensionEnabled(node.capacity.CPU, e.low.CPU) {
		score += math.Max(0, ratio(used.CPU, node.capacity.CPU)-e.high.CPU)
	}
	if e.dimensionEnabled(node.capacity.Memory, e.low.Memory) {
		score += math.Max(0, ratio(used.Memory, node.capacity.Memory)-e.high.Memory)
	}
	if e.dimensionEnabled(float64(node.capacity.Pods), e.low.Pods) {
		score += math.Max(0, ratio(float64(used.Pods), float64(node.capacity.Pods))-e.high.Pods)
	}
	return score
}

func (e *engine) projectedWithinHigh(node *nodeState, pod *podState) bool {
	used := e.usage(node)
	used.CPU += pod.pod.Requests.CPU
	used.Memory += pod.pod.Requests.Memory
	used.Pods++

	if e.dimensionEnabled(node.capacity.CPU, e.low.CPU) {
		if ratio(used.CPU, node.capacity.CPU) > e.high.CPU+1e-12 {
			return false
		}
	}
	if e.dimensionEnabled(node.capacity.Memory, e.low.Memory) {
		if ratio(used.Memory, node.capacity.Memory) > e.high.Memory+1e-12 {
			return false
		}
	}
	if e.dimensionEnabled(float64(node.capacity.Pods), e.low.Pods) {
		if ratio(float64(used.Pods), float64(node.capacity.Pods)) > e.high.Pods+1e-12 {
			return false
		}
	}
	return true
}

func (e *engine) podFitsNode(node *nodeState, pod *podState) bool {
	used := e.usage(node)
	if node.capacity.CPU > 0 && used.CPU+pod.pod.Requests.CPU > node.capacity.CPU+1e-12 {
		return false
	}
	if node.capacity.Memory > 0 && used.Memory+pod.pod.Requests.Memory > node.capacity.Memory+1e-12 {
		return false
	}
	if node.capacity.Pods > 0 && used.Pods+1 > node.capacity.Pods {
		return false
	}
	return true
}

func (e *engine) nodeAcceptsPod(node *nodeState, pod *podState) bool {
	labels := map[string]string{}
	for key, value := range node.labels {
		labels[key] = value
	}
	for key, value := range pod.pod.NodeSelector {
		if labels[key] != value {
			return false
		}
	}
	if pod.pod.blocksOnTaint(node.node.Taints, e.cfg.NodeTaints.IncludePreferNoSchedule) {
		return false
	}
	return e.podFitsNode(node, pod)
}

type targetOptions struct {
	allowed func(*nodeState) bool
	score   func(*nodeState) float64
}

func (e *engine) findTarget(pod *podState, source string, options targetOptions) (*nodeState, string) {
	var candidates []*nodeState
	for _, node := range e.nodeList {
		if node.node.Name == source || node.node.Unschedulable {
			continue
		}
		if options.allowed != nil && !options.allowed(node) {
			continue
		}
		if !e.nodeAcceptsPod(node, pod) {
			continue
		}
		candidates = append(candidates, node)
	}
	if len(candidates) == 0 {
		return nil, "no schedulable target with available capacity"
	}
	sort.SliceStable(candidates, func(i, j int) bool {
		left, right := candidates[i], candidates[j]
		if options.score != nil {
			ls, rs := options.score(left), options.score(right)
			if difference(ls, rs) > 1e-12 {
				return ls < rs
			}
		}
		return left.node.Name < right.node.Name
	})
	return candidates[0], ""
}

func (e *engine) targetUtilization(node *nodeState) float64 {
	used := e.usage(node)
	count := 0
	score := 0.0
	if node.capacity.CPU > 0 {
		score += ratio(used.CPU, node.capacity.CPU)
		count++
	}
	if node.capacity.Memory > 0 {
		score += ratio(used.Memory, node.capacity.Memory)
		count++
	}
	if node.capacity.Pods > 0 {
		score += ratio(float64(used.Pods), float64(node.capacity.Pods))
		count++
	}
	if count == 0 {
		return 0
	}
	return score / float64(count)
}

func difference(a, b float64) float64 {
	if a > b {
		return a - b
	}
	return b - a
}

func (e *engine) canSelect(pod *podState, strategy Strategy) (bool, string) {
	if pod.selected {
		return false, "already selected in this cycle"
	}
	if exempt, reason := pod.pod.exempt(e.cfg.CriticalPriority); exempt {
		return false, reason
	}
	if e.cooldownBlocked != nil && e.cooldownBlocked(pod) {
		return false, "eviction cooldown active"
	}
	if e.cfg.Limits.MaxPerNode > 0 && pod.node != nil && e.byNode[pod.node.node.Name] >= e.cfg.Limits.MaxPerNode {
		return false, "per-node eviction limit reached"
	}
	if e.cfg.Limits.MaxPerNamespace > 0 && e.byNS[pod.pod.Namespace] >= e.cfg.Limits.MaxPerNamespace {
		return false, "per-namespace eviction limit reached"
	}
	if e.cfg.Limits.MaxTotal > 0 && e.total >= e.cfg.Limits.MaxTotal {
		return false, "total eviction limit reached"
	}
	for _, budget := range e.budgets {
		if ok, reason := budget.permits(pod); !ok {
			return false, reason
		}
	}
	return true, ""
}

func (e *engine) commit(pod *podState, target *nodeState, strategy Strategy) {
	pod.selected = true
	if pod.node != nil {
		e.byNode[pod.node.node.Name]++
	}
	e.byNS[pod.pod.Namespace]++
	e.total++
	for _, budget := range e.budgets {
		budget.consume(pod)
	}
	if target != nil {
		target.reservations.CPU += pod.pod.Requests.CPU
		target.reservations.Memory += pod.pod.Requests.Memory
		target.reservations.Pods++
	}
	e.result.Evictions = append(e.result.Evictions, Eviction{
		PodUID:     pod.pod.UID,
		PodName:    pod.pod.Name,
		Namespace:  pod.pod.Namespace,
		NodeName:   pod.pod.NodeName,
		TargetNode: targetName(target),
		Strategy:   strategy,
		Requests:   pod.pod.Requests,
	})
}

func targetName(target *nodeState) string {
	if target == nil {
		return ""
	}
	return target.node.Name
}

func (e *engine) blocked(pod *podState, strategy Strategy, reason string) {
	if reason == "" {
		return
	}
	key := string(strategy) + "\x00" + pod.id + "\x00" + reason
	if _, ok := e.blockedSeen[key]; ok {
		return
	}
	e.blockedSeen[key] = struct{}{}
	e.result.Blocked = append(e.result.Blocked, BlockedEviction{
		PodUID:    pod.pod.UID,
		PodName:   pod.pod.Name,
		Namespace: pod.pod.Namespace,
		NodeName:  pod.pod.NodeName,
		Strategy:  strategy,
		Reason:    reason,
	})
}

func (e *engine) sortPods(pods []*podState, node *nodeState) {
	sort.SliceStable(pods, func(i, j int) bool {
		left, right := pods[i], pods[j]
		if left.pod.Priority != right.pod.Priority {
			return left.pod.Priority < right.pod.Priority
		}
		ls := e.podOverloadScore(left, node)
		rs := e.podOverloadScore(right, node)
		if difference(ls, rs) > 1e-12 {
			return ls > rs
		}
		if left.id != right.id {
			return left.id < right.id
		}
		return left.pod.Name < right.pod.Name
	})
}

func (e *engine) podOverloadScore(pod *podState, node *nodeState) float64 {
	if node == nil {
		return pod.pod.Requests.CPU + pod.pod.Requests.Memory
	}
	used := e.liveUsage(node)
	score := 0.0
	if e.dimensionEnabled(node.capacity.CPU, e.low.CPU) && ratio(used.CPU, node.capacity.CPU) > e.high.CPU {
		score += ratio(pod.pod.Requests.CPU, node.capacity.CPU)
	}
	if e.dimensionEnabled(node.capacity.Memory, e.low.Memory) && ratio(used.Memory, node.capacity.Memory) > e.high.Memory {
		score += ratio(pod.pod.Requests.Memory, node.capacity.Memory)
	}
	if e.dimensionEnabled(float64(node.capacity.Pods), e.low.Pods) && ratio(float64(used.Pods), float64(node.capacity.Pods)) > e.high.Pods {
		score += 1 / float64(node.capacity.Pods)
	}
	if score == 0 {
		return pod.pod.Requests.CPU + pod.pod.Requests.Memory
	}
	return score
}

func (e *engine) namespacePods(namespace string, selector LabelSelector, domainKey, topologyKey string) []*podState {
	var out []*podState
	for _, pod := range e.pods {
		if pod.selected || pod.node == nil {
			continue
		}
		if namespace != "" && pod.pod.Namespace != namespace {
			continue
		}
		if !selector.Matches(pod.pod.Labels) {
			continue
		}
		if topologyKey != "" {
			if _, ok := pod.node.labels[topologyKey]; !ok {
				continue
			}
			if domainKey != "" && pod.node.labels[topologyKey] != domainKey {
				continue
			}
		}
		out = append(out, pod)
	}
	return out
}

func (e *engine) warning(format string, args ...any) {
	e.result.Warnings = append(e.result.Warnings, fmt.Sprintf(format, args...))
}

func domainFor(node *nodeState, topologyKey string) string {
	return node.labels[topologyKey]
}

func podSortKey(pod *podState) string {
	return strings.Join([]string{pod.pod.Namespace, pod.pod.Name, pod.id}, "\x00")
}
