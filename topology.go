package scheduler

// TopologySpreadStatus describes the exact post-placement skew calculation for
// one constraint. It is exported for diagnostics and tests.
type TopologySpreadStatus struct {
	OK           bool
	MaxSkew      int32
	MinCount     int
	MaxCount     int
	Excess       int
	DomainCounts map[string]int
}

func (c *Cluster) topologySpreadStatus(pod Pod, node Node, constraint TopologySpreadConstraint) TopologySpreadStatus {
	status := TopologySpreadStatus{
		MaxSkew:      constraint.MaxSkew,
		DomainCounts: map[string]int{},
	}
	if constraint.TopologyKey == "" || !nodeEligibleForTopology(pod, node, constraint.TopologyKey) {
		return status
	}

	domains := map[string]struct{}{}
	for _, candidateNode := range c.Nodes {
		if !nodeEligibleForTopology(pod, candidateNode, constraint.TopologyKey) {
			continue
		}
		domains[candidateNode.Labels[constraint.TopologyKey]] = struct{}{}
	}
	// The candidate node must itself belong to an eligible domain.
	candidateDomain := node.Labels[constraint.TopologyKey]
	if _, exists := domains[candidateDomain]; !exists {
		return status
	}

	for domain := range domains {
		status.DomainCounts[domain] = 0
	}
	nodes := c.nodeMap()
	for _, existing := range c.Pods {
		if existing.Terminating || existing.NodeName == "" {
			continue
		}
		if existing.Namespace != pod.Namespace {
			continue
		}
		if !constraint.LabelSelector.Matches(existing.Labels) {
			continue
		}
		existingNode, ok := nodes[existing.NodeName]
		if !ok {
			continue
		}
		domain, ok := existingNode.Labels[constraint.TopologyKey]
		if !ok {
			continue
		}
		if _, counted := status.DomainCounts[domain]; counted {
			status.DomainCounts[domain]++
		}
	}

	// Account for this placement. Empty domains are already present with a
	// count of zero, which is the key maxSkew trap.
	status.DomainCounts[candidateDomain]++
	status.MinCount, status.MaxCount = topologyMinMax(status.DomainCounts)
	if constraint.MinDomains > 0 && int(constraint.MinDomains) > len(status.DomainCounts) {
		status.MinCount = 0
	}
	skew := status.MaxCount - status.MinCount
	if skew < 0 {
		skew = 0
	}
	maxSkew := int(constraint.MaxSkew)
	if maxSkew < 0 {
		maxSkew = 0
	}
	if skew > maxSkew {
		status.Excess = skew - maxSkew
	}
	status.OK = status.Excess == 0
	return status
}

// TopologySpreadStatus calculates the exact status for placing pod on node.
// It returns an unsatisfied status for an unknown node.
func (c *Cluster) TopologySpreadStatus(pod Pod, nodeName string, constraint TopologySpreadConstraint) TopologySpreadStatus {
	for _, node := range c.Nodes {
		if node.Name == nodeName {
			return c.topologySpreadStatus(pod, node, constraint)
		}
	}
	return TopologySpreadStatus{MaxSkew: constraint.MaxSkew, DomainCounts: map[string]int{}}
}

func nodeEligibleForTopology(pod Pod, node Node, topologyKey string) bool {
	if node.Unschedulable || node.Labels[topologyKey] == "" {
		return false
	}
	if !nodeSelectorMatches(pod.NodeSelector, node.Labels) {
		return false
	}
	if !requiredNodeAffinityMatches(pod.Affinity, node) {
		return false
	}
	if !toleratesHardTaints(pod.Tolerations, node.Taints) {
		return false
	}
	return true
}

func topologyMinMax(counts map[string]int) (int, int) {
	first := true
	minimum := 0
	maximum := 0
	for _, count := range counts {
		if first {
			minimum = count
			maximum = count
			first = false
			continue
		}
		if count < minimum {
			minimum = count
		}
		if count > maximum {
			maximum = count
		}
	}
	return minimum, maximum
}
