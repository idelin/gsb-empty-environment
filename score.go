package affinity

// NodeScore pairs a node with its raw and normalized scores.
type NodeScore struct {
	Node  string
	Raw   int
	Score int
}

// EffectiveWeight clamps a preferred term weight into the valid 0..100
// range. Kubernetes validates weights as 1..100; values outside are defensive
// inputs from callers.
func EffectiveWeight(weight int) int {
	if weight < 0 {
		return 0
	}
	if weight > MaxScore {
		return MaxScore
	}
	return weight
}

// RawScore computes the signed weighted sum for pod on nodeName:
//
//   - each preferred affinity term contributes +weight per matching peer in
//     the node's topology domain,
//   - each preferred anti-affinity term contributes -weight per matching peer.
//
// A node missing a preferred term's topology key contributes zero for that
// term (preferred rules never filter).
func (s *Scheduler) RawScore(pod *Pod, nodeName string) int {
	if pod == nil || pod.Affinity == nil {
		return 0
	}
	node, ok := s.cluster.Node(nodeName)
	if !ok {
		return 0
	}
	var raw int
	if affinity := pod.Affinity.PodAffinity; affinity != nil {
		for _, weighted := range affinity.PreferredDuringSchedulingIgnoredDuringExecution {
			term := weighted.PodAffinityTerm
			if !HasTopology(node, term.TopologyKey) {
				continue
			}
			hits := len(s.PeersForTerm(term, pod, nodeName))
			raw += EffectiveWeight(weighted.Weight) * hits
		}
	}
	if anti := pod.Affinity.PodAntiAffinity; anti != nil {
		for _, weighted := range anti.PreferredDuringSchedulingIgnoredDuringExecution {
			term := weighted.PodAffinityTerm
			if !HasTopology(node, term.TopologyKey) {
				continue
			}
			hits := len(s.PeersForTerm(term, pod, nodeName))
			raw -= EffectiveWeight(weighted.Weight) * hits
		}
	}
	return raw
}

// NormalizeScores min-max scales raw node scores into the inclusive [0,100]
// range. The node with the maximum raw score always receives 100 and the
// minimum receives 0. When every raw score is equal all nodes receive 100 so
// that uniform preferences remain tie-able by deterministic node order.
func NormalizeScores(raw map[string]int) map[string]int {
	normalized := make(map[string]int, len(raw))
	if len(raw) == 0 {
		return normalized
	}
	minimum, maximum := 0, 0
	first := true
	for _, value := range raw {
		if first {
			minimum, maximum = value, value
			first = false
			continue
		}
		if value < minimum {
			minimum = value
		}
		if value > maximum {
			maximum = value
		}
	}
	if maximum == minimum {
		for node := range raw {
			normalized[node] = MaxScore
		}
		return normalized
	}
	span := maximum - minimum
	for node, value := range raw {
		normalized[node] = (value - minimum) * MaxScore / span
	}
	return normalized
}

// Score returns the normalized 0..100 score for pod on nodeName, with
// normalization performed across every node in the cluster snapshot. For
// placement decisions use Scheduler.Schedule, which normalizes across the
// feasible nodes only (matching the scheduler's filter-then-score order).
func (s *Scheduler) Score(pod *Pod, nodeName string) int {
	raw := make(map[string]int, len(s.cluster.Nodes))
	for _, node := range s.cluster.Nodes {
		raw[node.Name] = s.RawScore(pod, node.Name)
	}
	return NormalizeScores(raw)[nodeName]
}

// ScoreNodes returns raw and normalized scores for every node in cluster
// order.
func (s *Scheduler) ScoreNodes(pod *Pod) []NodeScore {
	raw := make(map[string]int, len(s.cluster.Nodes))
	result := make([]NodeScore, 0, len(s.cluster.Nodes))
	for _, node := range s.cluster.Nodes {
		value := s.RawScore(pod, node.Name)
		raw[node.Name] = value
		result = append(result, NodeScore{Node: node.Name, Raw: value})
	}
	normalized := NormalizeScores(raw)
	for index := range result {
		result[index].Score = normalized[result[index].Node]
	}
	return result
}
