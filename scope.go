package affinity

// NamespaceScope resolves the namespace names a term applies to. The scope is
// the union of the static Namespaces list and the namespaces whose labels
// match NamespaceSelector. When neither field is provided, the rule owner's
// own namespace is used (the Kubernetes default). An explicitly provided but
// non-matching NamespaceSelector contributes no namespaces rather than
// falling back to the owner namespace.
func (s *Scheduler) NamespaceScope(term PodAffinityTerm, ownerNamespace string) map[string]bool {
	scope := make(map[string]bool)
	for _, namespace := range term.Namespaces {
		scope[namespace] = true
	}
	if term.NamespaceSelector != nil {
		for _, namespace := range s.cluster.Namespaces {
			if MatchesSelector(term.NamespaceSelector, namespace.Labels) {
				scope[namespace.Name] = true
			}
		}
	}
	if len(term.Namespaces) == 0 && term.NamespaceSelector == nil {
		if ownerNamespace == "" {
			ownerNamespace = DefaultNamespace
		}
		scope[ownerNamespace] = true
	}
	return scope
}

// HasTopology reports whether node carries the topology key.
func HasTopology(node Node, topologyKey string) bool {
	_, ok := node.Labels[topologyKey]
	return ok
}

// TopologyDomain returns the nodes that share the candidate node's value for
// topologyKey. It returns nil when the candidate node lacks the key, which
// means the term's topology domain is undefined.
func (s *Scheduler) TopologyDomain(candidateNodeName, topologyKey string) []Node {
	candidate, ok := s.cluster.Node(candidateNodeName)
	if !ok {
		return nil
	}
	want, ok := candidate.Labels[topologyKey]
	if !ok {
		return nil
	}
	domain := make([]Node, 0)
	for _, node := range s.cluster.Nodes {
		value, exists := node.Labels[topologyKey]
		if exists && value == want {
			domain = append(domain, node)
		}
	}
	return domain
}

// termMatchesPeer reports whether peer lies in the term's namespace scope and
// matches the effective selector built with owner as the rule owner.
func (s *Scheduler) termMatchesPeer(term PodAffinityTerm, owner, peer *Pod) bool {
	scope := s.NamespaceScope(term, owner.Namespace)
	if !scope[peer.Namespace] {
		return false
	}
	return MatchesSelector(EffectiveSelector(term, owner), peer.Labels)
}

// PeersForTerm returns the active pods in the candidate node's topology
// domain that match the term scope and selector. owner is the pod declaring
// the term and supplies the matchLabelKeys/mismatchLabelKeys values.
func (s *Scheduler) PeersForTerm(term PodAffinityTerm, owner *Pod, candidateNodeName string) []Pod {
	return s.peersForTermExcluding(term, owner, candidateNodeName, nil)
}

func (s *Scheduler) peersForTermExcluding(term PodAffinityTerm, owner *Pod, candidateNodeName string, exclude *Pod) []Pod {
	candidate, ok := s.cluster.Node(candidateNodeName)
	if !ok {
		return nil
	}
	candidateValue, hasTopology := candidate.Labels[term.TopologyKey]
	if !hasTopology {
		return nil
	}
	peers := make([]Pod, 0)
	for index := range s.cluster.Pods {
		peer := s.cluster.Pods[index]
		if !peer.Active() {
			continue
		}
		if exclude != nil && samePodIdentity(&peer, exclude) {
			continue
		}
		peerNode, ok := s.cluster.Node(peer.Node)
		if !ok {
			continue
		}
		peerValue, hasPeerTopology := peerNode.Labels[term.TopologyKey]
		if !hasPeerTopology || peerValue != candidateValue {
			continue
		}
		peerCopy := peer
		ownerCopy := owner
		if !s.termMatchesPeer(term, ownerCopy, &peerCopy) {
			continue
		}
		peers = append(peers, peer)
	}
	return peers
}

func samePodIdentity(a, b *Pod) bool {
	if a == nil || b == nil {
		return false
	}
	return a.Namespace == b.Namespace && a.Name == b.Name
}

func podNames(pods []Pod) []string {
	names := make([]string, 0, len(pods))
	for _, pod := range pods {
		names = append(names, pod.Key())
	}
	return names
}
