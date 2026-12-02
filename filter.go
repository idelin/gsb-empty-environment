package affinity

import "fmt"

// RejectionReason classifies why a node failed filtering.
type RejectionReason string

const (
	// ReasonUnknownNode means the candidate node is not in the cluster.
	ReasonUnknownNode RejectionReason = "unknown-node"
	// ReasonNilPod means Filter was called with a nil pod.
	ReasonNilPod RejectionReason = "nil-pod"
	// ReasonMissingTopologyKey means the node lacks the term topology key.
	ReasonMissingTopologyKey RejectionReason = "missing-topology-key"
	// ReasonRequiredAffinityUnsatisfied means a required affinity term has no peer.
	ReasonRequiredAffinityUnsatisfied RejectionReason = "required-affinity-unsatisfied"
	// ReasonRequiredAntiAffinityConflict means the new pod's own required
	// anti-affinity term found matching peers in the topology domain.
	ReasonRequiredAntiAffinityConflict RejectionReason = "required-anti-affinity-conflict"
	// ReasonReverseAntiAffinityConflict means an existing running pod's required
	// anti-affinity rule would be violated by the new pod (symmetric check).
	ReasonReverseAntiAffinityConflict RejectionReason = "reverse-anti-affinity-conflict"
)

// RuleDirection identifies which side of a symmetric rule pair produced a rejection.
type RuleDirection string

const (
	// DirectionSelf is a rule declared by the pod being scheduled.
	DirectionSelf RuleDirection = "self"
	// DirectionReverse is a rule declared by an already running pod.
	DirectionReverse RuleDirection = "reverse"
)

// Rejection describes one failed hard constraint for a candidate node.
type Rejection struct {
	Reason    RejectionReason
	Direction RuleDirection
	// RuleOwner is the namespace/name of the pod that declares the violated rule;
	// empty for the incoming pod's own rules.
	RuleOwner string
	// TermIndex is the index of the term within the relevant required list.
	TermIndex int
	// TopologyKey is the topology key of the offending term.
	TopologyKey string
	// Message is a human-readable explanation.
	Message string
	// Peers lists the pods responsible for the conflict (namespace/name).
	Peers []string
}

// FilterResult is the outcome of filtering one node.
type FilterResult struct {
	Node       string
	Eligible   bool
	Rejections []Rejection
}

// Filter runs every hard constraint against nodeName for pod:
//
//  1. the incoming pod's RequiredDuringSchedulingIgnoredDuringExecution
//     affinity terms must be satisfiable,
//  2. the incoming pod's Required anti-affinity terms must find no peer,
//  3. no already active pod's Required anti-affinity term may be violated by
//     placing pod on the node (the bidirectional/symmetry check).
//
// It returns Eligible=false with one Rejection per violated term.
func (s *Scheduler) Filter(pod *Pod, nodeName string) FilterResult {
	result := FilterResult{Node: nodeName, Eligible: true}

	node, ok := s.cluster.Node(nodeName)
	if !ok {
		result.Eligible = false
		result.Rejections = append(result.Rejections, Rejection{
			Reason:  ReasonUnknownNode,
			Message: fmt.Sprintf("affinity: node %q is not part of the cluster", nodeName),
		})
		return result
	}
	if pod == nil {
		result.Eligible = false
		result.Rejections = append(result.Rejections, Rejection{
			Reason:  ReasonNilPod,
			Message: "affinity: cannot filter a nil pod",
		})
		return result
	}
	normalizePodNamespace(pod)

	s.filterSelfRequired(pod, node, &result)
	s.filterReverseAntiAffinity(pod, node, &result)

	result.Eligible = len(result.Rejections) == 0
	return result
}

func (s *Scheduler) filterSelfRequired(pod *Pod, node Node, result *FilterResult) {
	if pod.Affinity == nil {
		return
	}
	if affinity := pod.Affinity.PodAffinity; affinity != nil {
		for index, term := range affinity.RequiredDuringSchedulingIgnoredDuringExecution {
			if !HasTopology(node, term.TopologyKey) {
				result.Rejections = append(result.Rejections, Rejection{
					Reason:      ReasonMissingTopologyKey,
					Direction:   DirectionSelf,
					TermIndex:   index,
					TopologyKey: term.TopologyKey,
					Message: fmt.Sprintf(
						"pod %s required podAffinity term %d: node %s lacks topology key %q",
						pod.Key(), index, node.Name, term.TopologyKey),
				})
				continue
			}
			peers := s.peersForTermExcluding(term, pod, node.Name, pod)
			if len(peers) == 0 {
				result.Rejections = append(result.Rejections, Rejection{
					Reason:      ReasonRequiredAffinityUnsatisfied,
					Direction:   DirectionSelf,
					TermIndex:   index,
					TopologyKey: term.TopologyKey,
					Message: fmt.Sprintf(
						"pod %s required podAffinity term %d: no matching peer in topology %s=%q on node %s",
						pod.Key(), index, term.TopologyKey, node.Labels[term.TopologyKey], node.Name),
				})
			}
		}
	}
	if anti := pod.Affinity.PodAntiAffinity; anti != nil {
		for index, term := range anti.RequiredDuringSchedulingIgnoredDuringExecution {
			if !HasTopology(node, term.TopologyKey) {
				result.Rejections = append(result.Rejections, Rejection{
					Reason:      ReasonMissingTopologyKey,
					Direction:   DirectionSelf,
					TermIndex:   index,
					TopologyKey: term.TopologyKey,
					Message: fmt.Sprintf(
						"pod %s required podAntiAffinity term %d: node %s lacks topology key %q",
						pod.Key(), index, node.Name, term.TopologyKey),
				})
				continue
			}
			peers := s.peersForTermExcluding(term, pod, node.Name, pod)
			if len(peers) > 0 {
				result.Rejections = append(result.Rejections, Rejection{
					Reason:      ReasonRequiredAntiAffinityConflict,
					Direction:   DirectionSelf,
					TermIndex:   index,
					TopologyKey: term.TopologyKey,
					Peers:       podNames(peers),
					Message: fmt.Sprintf(
						"pod %s required podAntiAffinity term %d conflicts with %d peer(s) in topology %s=%q: %v",
						pod.Key(), index, len(peers), term.TopologyKey, node.Labels[term.TopologyKey], podNames(peers)),
				})
			}
		}
	}
}

// filterReverseAntiAffinity enforces symmetry: for every active pod already
// in the cluster that declares a required anti-affinity term, the candidate
// placement is checked against that term using the existing pod as the rule
// owner (so matchLabelKeys values come from the existing pod).
func (s *Scheduler) filterReverseAntiAffinity(newPod *Pod, candidate Node, result *FilterResult) {
	for index := range s.cluster.Pods {
		owner := s.cluster.Pods[index]
		if !owner.Active() || samePodIdentity(&owner, newPod) {
			continue
		}
		if owner.Affinity == nil || owner.Affinity.PodAntiAffinity == nil {
			continue
		}
		terms := owner.Affinity.PodAntiAffinity.RequiredDuringSchedulingIgnoredDuringExecution
		for termIndex, term := range terms {
			rejection := s.reverseAntiViolation(newPod, candidate, &owner, term, termIndex)
			if rejection != nil {
				result.Rejections = append(result.Rejections, *rejection)
			}
		}
	}
}

func (s *Scheduler) reverseAntiViolation(newPod *Pod, candidate Node, owner *Pod, term PodAffinityTerm, termIndex int) *Rejection {
	ownerNode, ok := s.cluster.Node(owner.Node)
	if !ok {
		return nil
	}
	candidateValue, candidateHasTopology := candidate.Labels[term.TopologyKey]
	ownerValue, ownerHasTopology := ownerNode.Labels[term.TopologyKey]
	if !candidateHasTopology || !ownerHasTopology || candidateValue != ownerValue {
		return nil
	}
	scope := s.NamespaceScope(term, owner.Namespace)
	if !scope[newPod.Namespace] {
		return nil
	}
	if !MatchesSelector(EffectiveSelector(term, owner), newPod.Labels) {
		return nil
	}
	return &Rejection{
		Reason:      ReasonReverseAntiAffinityConflict,
		Direction:   DirectionReverse,
		RuleOwner:   owner.Key(),
		TermIndex:   termIndex,
		TopologyKey: term.TopologyKey,
		Peers:       []string{owner.Key()},
		Message: fmt.Sprintf(
			"new pod %s on node %s enters topology %s=%q already occupied by rule owner %s, whose required podAntiAffinity term %d selects the new pod",
			newPod.Key(), candidate.Name, term.TopologyKey, candidateValue, owner.Key(), termIndex),
	}
}
