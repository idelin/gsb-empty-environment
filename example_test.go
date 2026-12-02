package affinity_test

import (
	"fmt"

	"prescreen.local/ps-cff52e62a0"
)

// ExampleScheduler_Filter_bidirectionalTrap demonstrates the symmetry check:
// an existing guard pod's required anti-affinity repels the new web pod even
// though the new pod declares no affinity of its own.
func ExampleScheduler_Filter_bidirectionalTrap() {
	cluster := &affinity.Cluster{
		Nodes: []affinity.Node{
			{Name: "zone-a-node", Labels: map[string]string{"zone": "a"}},
			{Name: "zone-b-node", Labels: map[string]string{"zone": "b"}},
		},
		Pods: []affinity.Pod{{
			Name:      "guard",
			Namespace: "default",
			Node:      "zone-a-node",
			Phase:     affinity.PodPhaseRunning,
			Labels:    map[string]string{"app": "web"},
			Affinity: &affinity.Affinity{PodAntiAffinity: &affinity.PodAntiAffinity{
				RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{{
					LabelSelector: affinity.NewLabelSelector(map[string]string{"app": "web"}),
					TopologyKey:   "zone",
				}},
			}},
		}},
	}
	sched := affinity.NewScheduler(cluster)
	incoming := &affinity.Pod{
		Name:      "web",
		Namespace: "default",
		Labels:    map[string]string{"app": "web"},
	}
	for _, node := range []string{"zone-a-node", "zone-b-node"} {
		result := sched.Filter(incoming, node)
		reverse := hasRejection(result, affinity.ReasonReverseAntiAffinityConflict, "default/guard")
		fmt.Printf("%s eligible=%v reverse-rejection=%v\n", node, result.Eligible, reverse)
	}
	placement, err := sched.Schedule(incoming)
	if err != nil {
		fmt.Println("schedule error:", err)
		return
	}
	fmt.Printf("placed on %s (score %d)\n", placement.Node, placement.Score)
	// Output:
	// zone-a-node eligible=false reverse-rejection=true
	// zone-b-node eligible=true reverse-rejection=false
	// placed on zone-b-node (score 100)
}

// ExampleNormalizeScores shows weight normalization of raw weighted sums.
func ExampleNormalizeScores() {
	raw := map[string]int{"heavy": 100, "light": 5, "empty": 0}
	normalized := affinity.NormalizeScores(raw)
	fmt.Printf("heavy=%d light=%d empty=%d\n", normalized["heavy"], normalized["light"], normalized["empty"])
	// Output: heavy=100 light=5 empty=0
}
