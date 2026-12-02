package affinity_test

import (
	"testing"

	"prescreen.local/ps-cff52e62a0"
)

// labelMap builds a label map from alternating key/value arguments.
func labelMap(pairs ...string) map[string]string {
	if len(pairs)%2 != 0 {
		panic("labelMap requires an even number of arguments")
	}
	labels := make(map[string]string, len(pairs)/2)
	for index := 0; index < len(pairs); index += 2 {
		labels[pairs[index]] = pairs[index+1]
	}
	return labels
}

func zoneNode(name, zone string, extraPairs ...string) affinity.Node {
	pairs := append([]string{"zone", zone}, extraPairs...)
	return affinity.Node{Name: name, Labels: labelMap(pairs...)}
}

func activePod(name, namespace, node string, labels map[string]string, rules *affinity.Affinity) affinity.Pod {
	return affinity.Pod{
		Name:      name,
		Namespace: namespace,
		Labels:    labels,
		Node:      node,
		Phase:     affinity.PodPhaseRunning,
		Affinity:  rules,
	}
}

func webAntiTerm(modify func(*affinity.PodAffinityTerm)) affinity.PodAffinityTerm {
	term := affinity.PodAffinityTerm{
		LabelSelector: affinity.NewLabelSelector(labelMap("app", "web")),
		TopologyKey:   "zone",
	}
	if modify != nil {
		modify(&term)
	}
	return term
}

func assertEligible(t *testing.T, sched *affinity.Scheduler, pod *affinity.Pod, node string, want bool) affinity.FilterResult {
	t.Helper()
	result := sched.Filter(pod, node)
	if result.Eligible != want {
		t.Fatalf("Filter(%s, %s) eligible = %v, want %v; rejections: %+v", pod.Key(), node, result.Eligible, want, result.Rejections)
	}
	return result
}

func hasRejection(result affinity.FilterResult, reason affinity.RejectionReason, owner string) bool {
	for _, rejection := range result.Rejections {
		if rejection.Reason == reason && (owner == "" || rejection.RuleOwner == owner) {
			return true
		}
	}
	return false
}
