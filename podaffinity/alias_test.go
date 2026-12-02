package podaffinity_test

import (
	"testing"

	"prescreen.local/ps-cff52e62a0/podaffinity"
)

// TestAliasPackageImport exercises the conventional podaffinity import path
// and confirms the aliased API behaves identically to the root package.
func TestAliasPackageImport(t *testing.T) {
	cluster := &podaffinity.Cluster{
		Nodes: []podaffinity.Node{
			{Name: "n1", Labels: map[string]string{"zone": "z1"}},
			{Name: "n2", Labels: map[string]string{"zone": "z2"}},
		},
		Pods: []podaffinity.Pod{{
			Name: "guard", Namespace: "default", Node: "n1", Phase: podaffinity.PodPhaseRunning,
			Labels: map[string]string{"app": "web"},
			Affinity: &podaffinity.Affinity{PodAntiAffinity: &podaffinity.PodAntiAffinity{
				RequiredDuringSchedulingIgnoredDuringExecution: []podaffinity.PodAffinityTerm{{
					LabelSelector: podaffinity.NewLabelSelector(map[string]string{"app": "web"}),
					TopologyKey:   "zone",
				}},
			}},
		}},
	}
	sched := podaffinity.NewScheduler(cluster)
	incoming := &podaffinity.Pod{Name: "web", Namespace: "default", Labels: map[string]string{"app": "web"}}

	if result := sched.Filter(incoming, "n1"); result.Eligible {
		t.Fatal("alias API must enforce the reverse anti-affinity trap")
	}
	if result := sched.Filter(incoming, "n2"); !result.Eligible {
		t.Fatalf("n2 must be eligible via alias API: %+v", result.Rejections)
	}
	placement, err := sched.Schedule(incoming)
	if err != nil || placement.Node != "n2" {
		t.Fatalf("alias Schedule = %+v, %v", placement, err)
	}
	cluster.AddPod(podaffinity.Pod{
		Name: "web", Namespace: "default", Node: placement.Node, Phase: podaffinity.PodPhaseRunning,
		Labels: map[string]string{"app": "web"},
	})
	if violations := podaffinity.VerifyPlacement(cluster); len(violations) != 0 {
		t.Fatalf("alias verification found violations: %+v", violations)
	}
	if score := podaffinity.NormalizeScores(map[string]int{"a": 0, "b": 50, "c": 100}); score["b"] != 50 {
		t.Fatalf("alias NormalizeScores unexpected: %v", score)
	}
}
