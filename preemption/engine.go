package preemption

import (
	"fmt"
	"sort"
)

func EligibleToPreempt(preemptor *Pod) bool {
	return preemptor != nil && preemptor.PreemptionPolicy.AllowsPreemption()
}

func CheckVictimPriority(preemptor, victim *Pod) error {
	if preemptor == nil {
		return fmt.Errorf("%w: preemptor is nil", ErrInvalidRequest)
	}
	if victim == nil {
		return fmt.Errorf("%w: victim is nil", ErrInvalidRequest)
	}
	if victim.Priority >= preemptor.Priority {
		return fmt.Errorf("%w: victim %s priority %d is not below preemptor priority %d",
			ErrVictimPriorityNotLower, victim.UID, victim.Priority, preemptor.Priority)
	}
	return nil
}

func collectClusterPods(nodes []*Node) []*Pod {
	pods := make([]*Pod, 0)
	for _, node := range nodes {
		if node != nil {
			pods = append(pods, node.Pods...)
		}
	}
	return pods
}

func podIdentity(pod *Pod) string {
	if pod.UID != "" {
		return pod.UID
	}
	if pod.Name != "" {
		return pod.Name
	}
	return fmt.Sprintf("%p", pod)
}

func sortVictimsCanonical(victims []*Pod) {
	sort.SliceStable(victims, func(i, j int) bool {
		left, right := victims[i], victims[j]
		if left.Priority != right.Priority {
			return left.Priority > right.Priority
		}
		if !left.CreatedAt.Equal(right.CreatedAt) {
			return left.CreatedAt.Before(right.CreatedAt)
		}
		return podIdentity(left) < podIdentity(right)
	})
}

func reprieveOrder(victims []*Pod, sensitive map[*Pod]bool) []*Pod {
	order := append([]*Pod(nil), victims...)
	sort.SliceStable(order, func(i, j int) bool {
		left, right := order[i], order[j]
		leftProtected := sensitive[left]
		rightProtected := sensitive[right]
		if leftProtected != rightProtected {
			return leftProtected
		}
		if left.Priority != right.Priority {
			return left.Priority > right.Priority
		}
		if !left.CreatedAt.Equal(right.CreatedAt) {
			return left.CreatedAt.After(right.CreatedAt)
		}
		return podIdentity(left) < podIdentity(right)
	})
	return order
}

func SolveNode(node *Node, preemptor *Pod, pdbs []*PDB, clusterPods []*Pod, filters ...PlacementFilter) (*NodeResult, error) {
	if node == nil {
		return nil, fmt.Errorf("%w: node is nil", ErrInvalidRequest)
	}
	if preemptor == nil {
		return nil, fmt.Errorf("%w: preemptor is nil", ErrInvalidRequest)
	}

	baseSurvivors := make([]*Pod, 0, len(node.Pods))
	potentialVictims := make([]*Pod, 0)
	for _, pod := range node.Pods {
		if pod == nil {
			continue
		}
		if pod.Priority < preemptor.Priority {
			potentialVictims = append(potentialVictims, pod)
		} else {
			baseSurvivors = append(baseSurvivors, pod)
		}
	}

	result := &NodeResult{NodeName: node.Name}
	if len(potentialVictims) == 0 {
		result.Reason = "node has no pod with priority strictly lower than preemptor"
		return result, nil
	}

	if !placementFits(node, baseSurvivors, preemptor, filters) {
		result.Reason = "node does not fit preemptor after removing all lower-priority pods"
		return result, nil
	}

	sensitive := pdbSensitiveVictims(pdbs, potentialVictims, clusterPods)
	order := reprieveOrder(potentialVictims, sensitive)
	reprieved := make(map[*Pod]bool)
	returnedPods := make([]*Pod, 0, len(order))

	for _, victim := range order {
		trialSurvivors := make([]*Pod, 0, len(baseSurvivors)+len(returnedPods)+1)
		trialSurvivors = append(trialSurvivors, baseSurvivors...)
		trialSurvivors = append(trialSurvivors, returnedPods...)
		trialSurvivors = append(trialSurvivors, victim)
		if placementFits(node, trialSurvivors, preemptor, filters) {
			reprieved[victim] = true
			returnedPods = append(returnedPods, victim)
		}
	}

	victims := make([]*Pod, 0, len(potentialVictims)-len(returnedPods))
	for _, victim := range potentialVictims {
		if !reprieved[victim] {
			victims = append(victims, victim)
		}
	}
	sortVictimsCanonical(victims)

	uidList := make([]string, 0, len(victims))
	for _, victim := range victims {
		uidList = append(uidList, victim.UID)
	}
	numPDBViolations := CountPDBViolations(pdbs, victims, clusterPods)

	result.Feasible = true
	result.Victims = victims
	result.VictimUIDs = uidList
	result.NumPDBViolations = numPDBViolations
	result.Candidate = NewCandidate(node, victims, numPDBViolations)
	return result, nil
}

func SelectVictimsOnNode(node *Node, preemptor *Pod, pdbs []*PDB, clusterPods []*Pod, filters ...PlacementFilter) (*NodeResult, error) {
	return SolveNode(node, preemptor, pdbs, clusterPods, filters...)
}

func nominatedPodsForNode(request Request, node *Node) []*Pod {
	reservations := make([]*Pod, 0, len(request.NominatedPods)+len(node.NominatedPods))
	reservations = append(reservations, request.NominatedPods...)
	reservations = append(reservations, node.NominatedPods...)
	return reservations
}

func blockingHigherPriorityNominatedPod(nodeName string, preemptor *Pod, reservations []*Pod) *Pod {
	for _, nominated := range reservations {
		if nominated == nil {
			continue
		}
		if nominated.NominatedNodeName != "" && nominated.NominatedNodeName != nodeName {
			continue
		}
		if nominated.Priority > preemptor.Priority {
			return nominated
		}
	}
	return nil
}

func Decide(request Request) (*Plan, error) {
	if request.Preemptor == nil {
		return nil, fmt.Errorf("%w: preemptor is required", ErrInvalidRequest)
	}
	if len(request.Nodes) == 0 {
		return nil, fmt.Errorf("%w: at least one node is required", ErrInvalidRequest)
	}
	if !EligibleToPreempt(request.Preemptor) {
		return nil, fmt.Errorf("%w: preemptor %s uses policy %s",
			ErrPreemptionPolicyNever, request.Preemptor.UID, request.Preemptor.PreemptionPolicy)
	}

	clusterPods := collectClusterPods(request.Nodes)
	candidates := make([]*Candidate, 0)
	skips := make([]NodeSkip, 0)

	for _, node := range request.Nodes {
		if node == nil {
			skips = append(skips, NodeSkip{NodeName: "", Reason: "nil node"})
			continue
		}
		if request.Preemptor.NominatedNodeName != "" && request.Preemptor.NominatedNodeName != node.Name {
			skips = append(skips, NodeSkip{NodeName: node.Name, Reason: "preemptor already has a nomination for another node"})
			continue
		}
		if blocked := blockingHigherPriorityNominatedPod(node.Name, request.Preemptor, nominatedPodsForNode(request, node)); blocked != nil {
			skips = append(skips, NodeSkip{
				NodeName: node.Name,
				Reason:   fmt.Sprintf("higher-priority nominated pod %s reserves this node", podIdentity(blocked)),
			})
			continue
		}

		result, err := SolveNode(node, request.Preemptor, request.PDBs, clusterPods, request.Filters...)
		if err != nil {
			return nil, err
		}
		if !result.Feasible {
			skips = append(skips, NodeSkip{NodeName: node.Name, Reason: result.Reason})
			continue
		}
		if len(result.Victims) == 0 {
			skips = append(skips, NodeSkip{NodeName: node.Name, Reason: "preemptor already fits without eviction"})
			continue
		}
		candidates = append(candidates, result.Candidate)
	}

	if len(candidates) == 0 {
		return nil, &NoCandidateError{Skips: skips}
	}

	winner := PickOneNodeForPreemption(candidates)
	return &Plan{
		NodeName:          winner.NodeName,
		Node:              winner.Node,
		Victims:           append([]*Pod(nil), winner.Victims...),
		VictimUIDs:        append([]string(nil), winner.VictimUIDs...),
		NumPDBViolations:  winner.NumPDBViolations,
		NominatedNodeName: winner.NodeName,
		Candidate:         winner,
	}, nil
}
