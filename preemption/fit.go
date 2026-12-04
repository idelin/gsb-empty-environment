package preemption

func labelsMatch(nodeLabels map[string]string, selector map[string]string) bool {
	return LabelSelector(selector).Matches(nodeLabels)
}

func anyPodMatches(pods []*Pod, selector LabelSelector) bool {
	for _, pod := range pods {
		if pod != nil && selector.Matches(pod.Labels) {
			return true
		}
	}
	return false
}

func placementFits(node *Node, survivingPods []*Pod, preemptor *Pod, filters []PlacementFilter) bool {
	if !labelsMatch(node.Labels, preemptor.Affinity.NodeSelector) {
		return false
	}
	if len(preemptor.Affinity.RequiredNodeAffinity) > 0 {
		matched := false
		for _, selector := range preemptor.Affinity.RequiredNodeAffinity {
			if selector.Matches(node.Labels) {
				matched = true
				break
			}
		}
		if !matched {
			return false
		}
	}

	used := SumResources(survivingPods)
	AddResources(used, preemptor.Requests)
	if !ResourcesFit(used, node.ResourceLimit()) {
		return false
	}

	for _, term := range preemptor.Affinity.RequiredPodAffinity {
		if !anyPodMatches(survivingPods, term.Selector) {
			return false
		}
	}
	for _, term := range preemptor.Affinity.RequiredPodAntiAffinity {
		if anyPodMatches(survivingPods, term.Selector) {
			return false
		}
	}

	for _, filter := range filters {
		if filter != nil && !filter(node, survivingPods, preemptor) {
			return false
		}
	}
	return true
}
