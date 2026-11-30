package scheduler

func (c *Cluster) requiredPodAffinityMatches(pod Pod, node Node) bool {
	if pod.Affinity == nil || pod.Affinity.PodAffinity == nil {
		return true
	}
	for _, term := range pod.Affinity.PodAffinity.Required {
		if !c.podAffinityTermMatches(pod, node, term) {
			return false
		}
	}
	return true
}

func (c *Cluster) requiredPodAntiAffinityConflicts(pod Pod, node Node) bool {
	if pod.Affinity == nil || pod.Affinity.PodAntiAffinity == nil {
		return false
	}
	for _, term := range pod.Affinity.PodAntiAffinity.Required {
		if c.podAffinityTermMatches(pod, node, term) {
			return true
		}
	}
	return false
}

// podAffinityTermMatches reports whether at least one already-assigned pod
// matches the term in the candidate node's topology domain.
func (c *Cluster) podAffinityTermMatches(pod Pod, node Node, term PodAffinityTerm) bool {
	if term.TopologyKey == "" {
		return false
	}
	topologyValue := node.Labels[term.TopologyKey]
	if topologyValue == "" {
		return false
	}
	nodes := c.nodeMap()
	for _, existing := range c.Pods {
		if existing.NodeName == "" || existing.Terminating || existing.Key() == pod.Key() {
			continue
		}
		if !term.LabelSelector.Matches(existing.Labels) {
			continue
		}
		if !c.namespaceInTermScope(pod, existing.Namespace, term) {
			continue
		}
		existingNode, ok := nodes[existing.NodeName]
		if !ok {
			continue
		}
		if existingNode.Labels[term.TopologyKey] == topologyValue {
			return true
		}
	}
	return false
}

// existingAntiAffinityConflicts enforces the reverse direction of hard pod
// anti-affinity: an already placed pod's anti-affinity must not be broken by
// the candidate. This is what makes gang members mutually exclusive even when
// a member is placed after the pod that carries the constraint.
func (c *Cluster) existingAntiAffinityConflicts(pod Pod, node Node) bool {
	nodes := c.nodeMap()
	for _, existing := range c.Pods {
		if existing.NodeName == "" || existing.Terminating || existing.Key() == pod.Key() {
			continue
		}
		if existing.Affinity == nil || existing.Affinity.PodAntiAffinity == nil {
			continue
		}
		existingNode, ok := nodes[existing.NodeName]
		if !ok {
			continue
		}
		for _, term := range existing.Affinity.PodAntiAffinity.Required {
			if term.TopologyKey == "" {
				continue
			}
			if !term.LabelSelector.Matches(pod.Labels) {
				continue
			}
			if !c.namespaceInTermScope(existing, pod.Namespace, term) {
				continue
			}
			if existingNode.Labels[term.TopologyKey] == "" {
				continue
			}
			if existingNode.Labels[term.TopologyKey] == node.Labels[term.TopologyKey] {
				return true
			}
		}
	}
	return false
}

func (c *Cluster) namespaceInTermScope(pod Pod, namespace string, term PodAffinityTerm) bool {
	if len(term.Namespaces) == 0 {
		if namespace == pod.Namespace {
			return true
		}
	} else if containsString(term.Namespaces, namespace) {
		return true
	}
	if term.NamespaceSelector != nil {
		labels, ok := c.Namespaces[namespace]
		if ok && term.NamespaceSelector.Matches(labels) {
			return true
		}
	}
	return false
}
