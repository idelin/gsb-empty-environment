package affinity

import "fmt"

// ViolationKind classifies a post-placement constraint violation.
type ViolationKind string

const (
	// ViolationUnboundPod means a pod in the cluster has no node assignment.
	ViolationUnboundPod ViolationKind = "unbound-pod"
	// ViolationUnknownNode means a pod is bound to a node absent from the cluster.
	ViolationUnknownNode ViolationKind = "unknown-node"
	// ViolationMissingTopologyKey means a bound node lacks a term topology key.
	ViolationMissingTopologyKey ViolationKind = "missing-topology-key"
	// ViolationAffinityUnsatisfied means a required affinity term has no peer.
	ViolationAffinityUnsatisfied ViolationKind = "required-affinity-unsatisfied"
	// ViolationAntiConflict means a required anti-affinity term has a peer.
	ViolationAntiConflict ViolationKind = "required-anti-affinity-conflict"
	// ViolationReverseAnti means a pod violates another running pod's required
	// anti-affinity rule (symmetry audit).
	ViolationReverseAnti ViolationKind = "reverse-anti-affinity-conflict"
)

// Violation describes one hard-constraint breach found by Verify.
type Violation struct {
	Kind        ViolationKind
	Pod         string
	RuleOwner   string
	Node        string
	TermIndex   int
	TopologyKey string
	Detail      string
}

func (v Violation) Error() string {
	return v.Detail
}

// Verify performs an independent audit of the final cluster state:
//
//   - every active pod is bound to an existing node,
//   - every pod's own required affinity terms are satisfied and its required
//     anti-affinity terms have zero peers (excluding the pod itself),
//   - every active pod's required anti-affinity terms are checked against all
//     other active pods (the bidirectional symmetry audit).
//
// It returns all violations; an empty slice means a zero-violation placement.
func (s *Scheduler) Verify() []Violation {
	violations := make([]Violation, 0)

	for index := range s.cluster.Pods {
		pod := s.cluster.Pods[index]
		if !pod.Active() {
			continue
		}
		node, ok := s.cluster.Node(pod.Node)
		if !ok {
			violations = append(violations, Violation{
				Kind:   ViolationUnknownNode,
				Pod:    pod.Key(),
				Node:   pod.Node,
				Detail: fmt.Sprintf("pod %s is bound to unknown node %q", pod.Key(), pod.Node),
			})
			continue
		}
		s.verifySelfTerms(&pod, node, &violations)
	}

	for ownerIndex := range s.cluster.Pods {
		owner := s.cluster.Pods[ownerIndex]
		if !owner.Active() || owner.Affinity == nil || owner.Affinity.PodAntiAffinity == nil {
			continue
		}
		for termIndex, term := range owner.Affinity.PodAntiAffinity.RequiredDuringSchedulingIgnoredDuringExecution {
			for peerIndex := range s.cluster.Pods {
				peer := s.cluster.Pods[peerIndex]
				if !peer.Active() || samePodIdentity(&peer, &owner) {
					continue
				}
				peerNode, ok := s.cluster.Node(peer.Node)
				if !ok {
					continue
				}
				if rejection := s.reverseAntiViolation(&peer, peerNode, &owner, term, termIndex); rejection != nil {
					violations = append(violations, Violation{
						Kind:        ViolationReverseAnti,
						Pod:         peer.Key(),
						RuleOwner:   owner.Key(),
						Node:        peer.Node,
						TermIndex:   termIndex,
						TopologyKey: term.TopologyKey,
						Detail:      rejection.Message,
					})
				}
			}
		}
	}

	return violations
}

func (s *Scheduler) verifySelfTerms(pod *Pod, node Node, violations *[]Violation) {
	if pod.Affinity == nil {
		return
	}
	if affinity := pod.Affinity.PodAffinity; affinity != nil {
		for index, term := range affinity.RequiredDuringSchedulingIgnoredDuringExecution {
			if !HasTopology(node, term.TopologyKey) {
				*violations = append(*violations, Violation{
					Kind: ViolationMissingTopologyKey, Pod: pod.Key(), Node: node.Name,
					TermIndex: index, TopologyKey: term.TopologyKey,
					Detail: fmt.Sprintf("pod %s affinity term %d: node %s lacks topology key %q", pod.Key(), index, node.Name, term.TopologyKey),
				})
				continue
			}
			peers := s.peersForTermExcluding(term, pod, node.Name, pod)
			if len(peers) == 0 {
				*violations = append(*violations, Violation{
					Kind: ViolationAffinityUnsatisfied, Pod: pod.Key(), Node: node.Name,
					TermIndex: index, TopologyKey: term.TopologyKey,
					Detail: fmt.Sprintf("pod %s affinity term %d unsatisfied on %s", pod.Key(), index, node.Name),
				})
			}
		}
	}
	if anti := pod.Affinity.PodAntiAffinity; anti != nil {
		for index, term := range anti.RequiredDuringSchedulingIgnoredDuringExecution {
			if !HasTopology(node, term.TopologyKey) {
				*violations = append(*violations, Violation{
					Kind: ViolationMissingTopologyKey, Pod: pod.Key(), Node: node.Name,
					TermIndex: index, TopologyKey: term.TopologyKey,
					Detail: fmt.Sprintf("pod %s anti-affinity term %d: node %s lacks topology key %q", pod.Key(), index, node.Name, term.TopologyKey),
				})
				continue
			}
			peers := s.peersForTermExcluding(term, pod, node.Name, pod)
			if len(peers) > 0 {
				*violations = append(*violations, Violation{
					Kind: ViolationAntiConflict, Pod: pod.Key(), Node: node.Name,
					TermIndex: index, TopologyKey: term.TopologyKey,
					Detail: fmt.Sprintf("pod %s anti-affinity term %d conflicts with %v", pod.Key(), index, podNames(peers)),
				})
			}
		}
	}
}
