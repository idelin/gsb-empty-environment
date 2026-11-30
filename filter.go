package scheduler

import (
	"fmt"
	"sort"
	"strconv"
)

type candidate struct {
	node  Node
	score int64
}

func (c *Cluster) nodeMap() map[string]Node {
	nodes := make(map[string]Node, len(c.Nodes))
	for _, node := range c.Nodes {
		nodes[node.Name] = node
	}
	return nodes
}

func (c *Cluster) usedResources(nodeName string) ResourceList {
	used := ResourceList{}
	for _, node := range c.Nodes {
		if node.Name == nodeName {
			used = node.Allocated.Clone()
			if used == nil {
				used = ResourceList{}
			}
			break
		}
	}
	for _, pod := range c.Pods {
		if pod.NodeName != nodeName || pod.Terminating {
			continue
		}
		used.Add(pod.Resources)
	}
	return used
}

func (c *Cluster) nodeHasCapacity(node Node, pod Pod) bool {
	used := c.usedResources(node.Name)
	remaining := node.Allocatable.Clone()
	if remaining == nil {
		remaining = ResourceList{}
	}
	for name, quantity := range used {
		remaining[name] -= quantity
	}
	return remaining.Covers(pod.Resources)
}

func (c *Cluster) podExistsAssigned(pod Pod) bool {
	for _, existing := range c.Pods {
		if existing.Key() == pod.Key() && existing.NodeName != "" {
			return true
		}
	}
	return false
}

func (c *Cluster) podExists(pod Pod) bool {
	for _, existing := range c.Pods {
		if existing.Key() == pod.Key() {
			return true
		}
	}
	return false
}

func (c *Cluster) removePods(keys map[string]struct{}) *Cluster {
	out := c.Clone()
	if len(keys) == 0 {
		return out
	}
	filtered := out.Pods[:0]
	for _, pod := range out.Pods {
		if _, remove := keys[pod.Key()]; remove {
			continue
		}
		filtered = append(filtered, pod)
	}
	out.Pods = filtered
	return out
}

func (c *Cluster) addPod(pod Pod, nodeName string) {
	pod.NodeName = nodeName
	c.Pods = append(c.Pods, pod.Clone())
}

func (c *Cluster) feasibleCandidates(pod Pod) ([]candidate, []string) {
	candidates := make([]candidate, 0, len(c.Nodes))
	reasons := make([]string, 0)
	for _, node := range c.Nodes {
		if reason := c.nodeFilterReason(pod, node); reason != "" {
			reasons = append(reasons, fmt.Sprintf("%s: %s", node.Name, reason))
			continue
		}
		score := c.scoreNode(pod, node)
		candidates = append(candidates, candidate{node: node, score: score})
	}
	sort.Slice(candidates, func(i, j int) bool {
		if candidates[i].score != candidates[j].score {
			return candidates[i].score > candidates[j].score
		}
		return candidates[i].node.Name < candidates[j].node.Name
	})
	return candidates, reasons
}

func (c *Cluster) nodeFilterReason(pod Pod, node Node) string {
	if node.Unschedulable {
		return "node is unschedulable"
	}
	if !nodeSelectorMatches(pod.NodeSelector, node.Labels) {
		return "node selector does not match"
	}
	if !requiredNodeAffinityMatches(pod.Affinity, node) {
		return "required node affinity does not match"
	}
	if !toleratesHardTaints(pod.Tolerations, node.Taints) {
		return "untolerated taint"
	}
	if !c.nodeHasCapacity(node, pod) {
		return "insufficient resources"
	}
	if !c.requiredPodAffinityMatches(pod, node) {
		return "required pod affinity is not satisfied"
	}
	if c.requiredPodAntiAffinityConflicts(pod, node) {
		return "required pod anti-affinity is violated"
	}
	if c.existingAntiAffinityConflicts(pod, node) {
		return "existing pod anti-affinity is violated"
	}
	for _, constraint := range pod.TopologySpreadConstraints {
		status := c.topologySpreadStatus(pod, node, constraint)
		if constraint.WhenUnsatisfiable == DoNotSchedule && !status.OK {
			return "topology spread constraint is violated"
		}
	}
	return ""
}

// FilterNodes returns the names of all nodes that pass every hard filter for
// pod, in deterministic score order. It does not mutate the cluster.
func (c *Cluster) FilterNodes(pod Pod) []string {
	candidates, _ := c.feasibleCandidates(pod)
	names := make([]string, len(candidates))
	for i, candidate := range candidates {
		names[i] = candidate.node.Name
	}
	return names
}

// ScoreNode scores a feasible pod/node pair. Scores are only comparable for
// the same pod and are deliberately deterministic.
func (c *Cluster) ScoreNode(pod Pod, nodeName string) (int64, bool) {
	for _, node := range c.Nodes {
		if node.Name != nodeName {
			continue
		}
		if c.nodeFilterReason(pod, node) != "" {
			return 0, false
		}
		return c.scoreNode(pod, node), true
	}
	return 0, false
}

func (c *Cluster) scoreNode(pod Pod, node Node) int64 {
	var score int64
	used := c.usedResources(node.Name)
	balance := int64(0)
	resourceCount := int64(0)
	for _, name := range sortedKeys(node.Allocatable) {
		capacity := node.Allocatable[name]
		if capacity <= 0 {
			continue
		}
		free := capacity - used[name]
		if free < 0 {
			free = 0
		}
		balance += free * 1000 / capacity
		resourceCount++
	}
	if resourceCount > 0 {
		score += 1000 + balance/resourceCount
	}

	if pod.Affinity != nil && pod.Affinity.NodeAffinity != nil {
		for _, preferred := range pod.Affinity.NodeAffinity.Preferred {
			if nodeSelectorTermMatches(preferred.Preference, node.Labels) {
				score += int64(nonNegativeWeight(preferred.Weight)) * 100
			}
		}
	}
	score += c.podAffinityScore(pod, node)

	for _, taint := range node.Taints {
		if taint.Effect == TaintPreferNoSchedule && !toleratesTaint(pod.Tolerations, taint) {
			score -= 500
		}
	}

	for _, constraint := range pod.TopologySpreadConstraints {
		status := c.topologySpreadStatus(pod, node, constraint)
		if status.Excess > 0 {
			if constraint.WhenUnsatisfiable == ScheduleAnyway {
				score -= int64(status.Excess) * 1000
			} else {
				score -= int64(status.Excess) * 10000
			}
		}
	}
	return score
}

func (c *Cluster) podAffinityScore(pod Pod, node Node) int64 {
	if pod.Affinity == nil {
		return 0
	}
	var score int64
	if pod.Affinity.PodAffinity != nil {
		for _, preferred := range pod.Affinity.PodAffinity.Preferred {
			if c.podAffinityTermMatches(pod, node, preferred.Term) {
				score += int64(nonNegativeWeight(preferred.Weight)) * 100
			}
		}
	}
	if pod.Affinity.PodAntiAffinity != nil {
		for _, preferred := range pod.Affinity.PodAntiAffinity.Preferred {
			if c.podAffinityTermMatches(pod, node, preferred.Term) {
				score -= int64(nonNegativeWeight(preferred.Weight)) * 100
			}
		}
	}
	return score
}

func nonNegativeWeight(weight int32) int32 {
	if weight < 0 {
		return 0
	}
	return weight
}

func nodeSelectorMatches(selector map[string]string, labels map[string]string) bool {
	for key, value := range selector {
		actual, exists := labels[key]
		if !exists || actual != value {
			return false
		}
	}
	return true
}

func requiredNodeAffinityMatches(affinity *Affinity, node Node) bool {
	if affinity == nil || affinity.NodeAffinity == nil || affinity.NodeAffinity.Required == nil {
		return true
	}
	terms := affinity.NodeAffinity.Required.NodeSelectorTerms
	if len(terms) == 0 {
		return true
	}
	for _, term := range terms {
		if nodeSelectorTermMatches(term, node.Labels) {
			return true
		}
	}
	return false
}

func nodeSelectorTermMatches(term NodeSelectorTerm, labels map[string]string) bool {
	if len(term.MatchExpressions) == 0 {
		return false
	}
	for _, requirement := range term.MatchExpressions {
		if !matchesLabelRequirement(labels, LabelSelectorRequirement{
			Key:      requirement.Key,
			Operator: requirement.Operator,
			Values:   requirement.Values,
		}) {
			return false
		}
	}
	return true
}

func toleratesHardTaints(tolerations []Toleration, taints []Taint) bool {
	for _, taint := range taints {
		if taint.Effect != TaintNoSchedule && taint.Effect != TaintNoExecute {
			continue
		}
		if !toleratesTaint(tolerations, taint) {
			return false
		}
	}
	return true
}

func toleratesTaint(tolerations []Toleration, taint Taint) bool {
	for _, toleration := range tolerations {
		if toleration.Effect != "" && toleration.Effect != taint.Effect {
			continue
		}
		operator := toleration.Operator
		if operator == "" {
			operator = TolerationEqual
		}
		if toleration.Key == "" && operator == TolerationExists {
			return true
		}
		if toleration.Key != taint.Key {
			continue
		}
		switch operator {
		case TolerationExists:
			return true
		case TolerationEqual:
			if toleration.Value == taint.Value {
				return true
			}
		}
	}
	return false
}

func compareNumericStrings(left, right string, greater bool) bool {
	leftValue, leftErr := strconv.ParseInt(left, 10, 64)
	rightValue, rightErr := strconv.ParseInt(right, 10, 64)
	if leftErr != nil || rightErr != nil {
		if greater {
			return left > right
		}
		return left < right
	}
	if greater {
		return leftValue > rightValue
	}
	return leftValue < rightValue
}
