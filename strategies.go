package descheduler

import (
	"fmt"
	"math"
	"sort"
	"strings"
)

func (e *engine) runLowNodeUtilization() {
	if !e.cfg.LowNodeUtilization.Enabled {
		return
	}

	lowNodes := e.lowUtilizationNodes()
	if len(lowNodes) == 0 {
		e.warning("LowNodeUtilization: no underutilized node can accept evicted pods")
		return
	}

	for {
		sourceNodes := e.highUtilizationNodes()
		if len(sourceNodes) == 0 {
			return
		}
		lowNodes = e.lowUtilizationNodes()
		if len(lowNodes) == 0 {
			e.warning("LowNodeUtilization: no underutilized target remains")
			return
		}

		progress := false
		for _, source := range sourceNodes {
			candidates := e.lowUtilizationCandidates(source)
			for _, candidate := range candidates {
				if ok, reason := e.canSelect(candidate, StrategyLowNodeUtilization); !ok {
					if !isInformationalExemption(reason) {
						e.blocked(candidate, StrategyLowNodeUtilization, reason)
					}
					continue
				}
				target, reason := e.findTarget(candidate, source.node.Name, targetOptions{
					allowed: func(node *nodeState) bool {
						return e.isUnderLow(node) && e.projectedWithinHigh(node, candidate)
					},
					score: e.targetUtilization,
				})
				if target == nil {
					e.blocked(candidate, StrategyLowNodeUtilization, reason)
					continue
				}
				e.commit(candidate, target, StrategyLowNodeUtilization)
				progress = true
				break
			}
			if progress {
				break
			}
		}
		if !progress {
			e.warning("LowNodeUtilization: no eviction can improve utilization without violating safety checks")
			return
		}
	}
}

func (e *engine) lowUtilizationNodes() []*nodeState {
	var nodes []*nodeState
	for _, node := range e.nodeList {
		if node.node.Unschedulable {
			continue
		}
		if e.isUnderLow(node) {
			nodes = append(nodes, node)
		}
	}
	sort.SliceStable(nodes, func(i, j int) bool {
		left, right := nodes[i], nodes[j]
		ls, rs := e.targetUtilization(left), e.targetUtilization(right)
		if difference(ls, rs) > 1e-12 {
			return ls < rs
		}
		return left.node.Name < right.node.Name
	})
	return nodes
}

func (e *engine) highUtilizationNodes() []*nodeState {
	var nodes []*nodeState
	for _, node := range e.nodeList {
		if e.isOverHigh(node) {
			nodes = append(nodes, node)
		}
	}
	sort.SliceStable(nodes, func(i, j int) bool {
		left, right := nodes[i], nodes[j]
		ls, rs := e.overloadScore(left), e.overloadScore(right)
		if difference(ls, rs) > 1e-12 {
			return ls > rs
		}
		return left.node.Name < right.node.Name
	})
	return nodes
}

func (e *engine) lowUtilizationCandidates(node *nodeState) []*podState {
	var candidates []*podState
	for _, pod := range node.pods {
		if pod.selected {
			continue
		}
		if exempt, _ := pod.pod.exempt(e.cfg.CriticalPriority); exempt {
			continue
		}
		if !e.canReduceOverload(node, pod) {
			continue
		}
		candidates = append(candidates, pod)
	}
	e.sortPods(candidates, node)
	return candidates
}

func (e *engine) canReduceOverload(node *nodeState, pod *podState) bool {
	used := e.liveUsage(node)
	if e.dimensionEnabled(node.capacity.CPU, e.low.CPU) &&
		ratio(used.CPU, node.capacity.CPU) > e.high.CPU &&
		pod.pod.Requests.CPU > 0 {
		return true
	}
	if e.dimensionEnabled(node.capacity.Memory, e.low.Memory) &&
		ratio(used.Memory, node.capacity.Memory) > e.high.Memory &&
		pod.pod.Requests.Memory > 0 {
		return true
	}
	if e.dimensionEnabled(float64(node.capacity.Pods), e.low.Pods) &&
		ratio(float64(used.Pods), float64(node.capacity.Pods)) > e.high.Pods {
		return true
	}
	return false
}

func (e *engine) runNodeTaints() {
	if !e.cfg.NodeTaints.Enabled && !e.cfg.RemovePodsViolatingNodeTaints {
		return
	}

	nodes := append([]*nodeState(nil), e.nodeList...)
	sort.SliceStable(nodes, func(i, j int) bool {
		return nodes[i].node.Name < nodes[j].node.Name
	})
	for _, node := range nodes {
		var candidates []*podState
		for _, pod := range node.pods {
			if pod.selected {
				continue
			}
			if pod.pod.blocksOnTaint(node.node.Taints, e.cfg.NodeTaints.IncludePreferNoSchedule) {
				candidates = append(candidates, pod)
			}
		}
		sort.SliceStable(candidates, func(i, j int) bool {
			return podSortKey(candidates[i]) < podSortKey(candidates[j])
		})

		for _, candidate := range candidates {
			if ok, reason := e.canSelect(candidate, StrategyNodeTaints); !ok {
				if !isInformationalExemption(reason) {
					e.blocked(candidate, StrategyNodeTaints, reason)
				}
				continue
			}
			target, reason := e.findTarget(candidate, node.node.Name, targetOptions{
				score: e.targetUtilization,
			})
			if target == nil {
				e.blocked(candidate, StrategyNodeTaints, reason)
				continue
			}
			e.commit(candidate, target, StrategyNodeTaints)
		}
	}
}

type spreadInstance struct {
	constraint TopologySpreadConstraint
	namespace  string
	key        string
}

func (e *engine) runTopologySpread() {
	if !e.cfg.TopologySpread.Enabled && !e.cfg.RemovePodsViolatingTopologySpreadConstraint {
		return
	}

	instances := e.spreadInstances()
	for _, instance := range instances {
		e.rebalanceSpread(instance)
	}
}

func (e *engine) spreadInstances() []spreadInstance {
	seen := make(map[string]struct{})
	var instances []spreadInstance

	add := func(constraint TopologySpreadConstraint, namespace string) {
		constraint.Namespace = namespace
		key := spreadKey(constraint)
		if _, ok := seen[key]; ok {
			return
		}
		seen[key] = struct{}{}
		instances = append(instances, spreadInstance{
			constraint: constraint,
			namespace:  namespace,
			key:        key,
		})
	}

	for _, constraint := range e.topologyConstraints {
		if !constraint.isHard() && !e.cfg.TopologySpread.IncludeSoftConstraints {
			continue
		}
		if constraint.Namespace != "" {
			add(constraint, constraint.Namespace)
			continue
		}
		for _, namespace := range e.namespacesMatching(constraint.Selector) {
			add(constraint, namespace)
		}
	}

	for _, pod := range e.pods {
		for _, constraints := range [][]TopologySpreadConstraint{pod.pod.TopologyConstraints, pod.pod.TopologySpreadConstraints} {
			for _, constraint := range constraints {
				if !constraint.isHard() && !e.cfg.TopologySpread.IncludeSoftConstraints {
					continue
				}
				add(constraint, pod.pod.Namespace)
			}
		}
	}

	sort.SliceStable(instances, func(i, j int) bool {
		return instances[i].key < instances[j].key
	})
	return instances
}

func (e *engine) namespacesMatching(selector LabelSelector) []string {
	seen := make(map[string]struct{})
	for _, pod := range e.pods {
		if selector.Matches(pod.pod.Labels) {
			seen[pod.pod.Namespace] = struct{}{}
		}
	}
	namespaces := make([]string, 0, len(seen))
	for namespace := range seen {
		namespaces = append(namespaces, namespace)
	}
	sort.Strings(namespaces)
	return namespaces
}

func (e *engine) spreadDomains(topologyKey string) []string {
	domains := make(map[string]*nodeState)
	for _, node := range e.nodeList {
		if node.node.Unschedulable {
			continue
		}
		domain, ok := node.labels[topologyKey]
		if !ok || domain == "" {
			continue
		}
		domains[domain] = node
	}
	keys := make([]string, 0, len(domains))
	for domain := range domains {
		keys = append(keys, domain)
	}
	sort.Strings(keys)
	return keys
}

func (e *engine) spreadCounts(instance spreadInstance, domains []string) map[string]int {
	counts := make(map[string]int, len(domains))
	for _, domain := range domains {
		counts[domain] = 0
	}
	for _, pod := range e.pods {
		if pod.selected || pod.node == nil {
			continue
		}
		if instance.namespace != "" && pod.pod.Namespace != instance.namespace {
			continue
		}
		if !instance.constraint.Selector.Matches(pod.pod.Labels) {
			continue
		}
		domain, ok := pod.node.labels[instance.constraint.TopologyKey]
		if !ok {
			continue
		}
		if _, tracked := counts[domain]; tracked {
			counts[domain]++
		}
	}
	return counts
}

func (e *engine) rebalanceSpread(instance spreadInstance) {
	domains := e.spreadDomains(instance.constraint.TopologyKey)
	if len(domains) == 0 {
		e.warning("TopologySpread: no eligible domains for topology key %q", instance.constraint.TopologyKey)
		return
	}

	maxSkew := instance.constraint.maxSkew()
	minDomains := instance.constraint.MinDomains
	if minDomains > len(domains) {
		e.warning(
			"TopologySpread: constraint for %q has %d eligible domains, fewer than minDomains=%d; eviction cannot create a new domain",
			instance.constraint.TopologyKey, len(domains), minDomains,
		)
		return
	}

	placements := make(map[string]int, len(domains))

	for {
		counts := e.spreadCounts(instance, domains)
		for _, domain := range domains {
			counts[domain] += placements[domain]
		}
		globalMin, globalMax := spreadBounds(counts, domains)
		if globalMax-globalMin <= maxSkew {
			return
		}

		var sourceDomains []string
		for _, domain := range domains {
			sourceDomains = append(sourceDomains, domain)
		}
		sort.SliceStable(sourceDomains, func(i, j int) bool {
			if counts[sourceDomains[i]] != counts[sourceDomains[j]] {
				return counts[sourceDomains[i]] > counts[sourceDomains[j]]
			}
			return sourceDomains[i] < sourceDomains[j]
		})

		progress := false
		for _, sourceDomain := range sourceDomains {
			candidates := e.spreadCandidates(instance, sourceDomain)
			if len(candidates) == 0 {
				continue
			}

			targetDomains := make([]string, 0, len(domains)-1)
			for _, domain := range domains {
				if domain == sourceDomain {
					continue
				}
				// A move only makes progress when the destination has
				// at least two fewer pods. Otherwise the destination
				// simply replaces the source as the new maximum and
				// the plan can oscillate forever.
				if counts[domain]+1 > counts[sourceDomain]-1 {
					continue
				}
				targetDomains = append(targetDomains, domain)
			}
			sort.SliceStable(targetDomains, func(i, j int) bool {
				if counts[targetDomains[i]] != counts[targetDomains[j]] {
					return counts[targetDomains[i]] < counts[targetDomains[j]]
				}
				return targetDomains[i] < targetDomains[j]
			})

			for _, targetDomain := range targetDomains {
				for _, candidate := range candidates {
					if ok, reason := e.canSelect(candidate, StrategyTopologySpread); !ok {
						if !isInformationalExemption(reason) {
							e.blocked(candidate, StrategyTopologySpread, reason)
						}
						continue
					}

					target, reason := e.findTarget(candidate, candidate.node.node.Name, targetOptions{
						allowed: func(node *nodeState) bool {
							return domainFor(node, instance.constraint.TopologyKey) == targetDomain
						},
						score: e.targetUtilization,
					})
					if target == nil {
						e.blocked(candidate, StrategyTopologySpread, reason)
						continue
					}
					e.commit(candidate, target, StrategyTopologySpread)
					placements[targetDomain]++
					progress = true
					break
				}
				if progress {
					break
				}
			}
			if progress {
				break
			}
		}
		if !progress {
			e.warning(
				"TopologySpread: unable to restore maxSkew=%d for %q without violating safety checks",
				maxSkew, instance.constraint.TopologyKey,
			)
			return
		}
	}
}

func (e *engine) spreadCandidates(instance spreadInstance, domain string) []*podState {
	var candidates []*podState
	for _, pod := range e.pods {
		if pod.selected || pod.node == nil {
			continue
		}
		if instance.namespace != "" && pod.pod.Namespace != instance.namespace {
			continue
		}
		if !instance.constraint.Selector.Matches(pod.pod.Labels) {
			continue
		}
		if pod.node.labels[instance.constraint.TopologyKey] != domain {
			continue
		}
		if exempt, _ := pod.pod.exempt(e.cfg.CriticalPriority); exempt {
			continue
		}
		candidates = append(candidates, pod)
	}
	sort.SliceStable(candidates, func(i, j int) bool {
		left, right := candidates[i], candidates[j]
		if left.pod.Priority != right.pod.Priority {
			return left.pod.Priority < right.pod.Priority
		}
		return podSortKey(left) < podSortKey(right)
	})
	return candidates
}

func spreadBounds(counts map[string]int, domains []string) (int, int) {
	if len(domains) == 0 {
		return 0, 0
	}
	globalMin := math.MaxInt
	globalMax := math.MinInt
	for _, domain := range domains {
		count := counts[domain]
		if count < globalMin {
			globalMin = count
		}
		if count > globalMax {
			globalMax = count
		}
	}
	return globalMin, globalMax
}

func spreadKey(constraint TopologySpreadConstraint) string {
	var builder strings.Builder
	builder.WriteString(constraint.Namespace)
	builder.WriteByte('\x00')
	builder.WriteString(constraint.TopologyKey)
	builder.WriteByte('\x00')
	builder.WriteString(fmt.Sprintf("%d\x00%d\x00%s\x00", constraint.maxSkew(), constraint.MinDomains, constraint.WhenUnsatisfiable))
	builder.WriteString(selectorKey(constraint.Selector))
	return builder.String()
}

func selectorKey(selector LabelSelector) string {
	var builder strings.Builder
	keys := make([]string, 0, len(selector.MatchLabels))
	for key := range selector.MatchLabels {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	for _, key := range keys {
		builder.WriteString("l:")
		builder.WriteString(key)
		builder.WriteByte('=')
		builder.WriteString(selector.MatchLabels[key])
		builder.WriteByte('\x00')
	}

	expressions := append([]LabelSelectorRequirement(nil), selector.MatchExpressions...)
	sort.SliceStable(expressions, func(i, j int) bool {
		left, right := expressions[i], expressions[j]
		if left.Key != right.Key {
			return left.Key < right.Key
		}
		return left.Operator < right.Operator
	})
	for _, expression := range expressions {
		values := append([]string(nil), expression.Values...)
		sort.Strings(values)
		builder.WriteString("e:")
		builder.WriteString(expression.Key)
		builder.WriteByte(':')
		builder.WriteString(string(expression.Operator))
		builder.WriteByte(':')
		builder.WriteString(strings.Join(values, ","))
		builder.WriteByte('\x00')
	}
	return builder.String()
}

func isInformationalExemption(reason string) bool {
	switch reason {
	case "daemonset pod", "mirror pod", "pod owns local storage", "pod is explicitly critical", "critical priority":
		return true
	default:
		return false
	}
}
