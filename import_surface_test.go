package autoscaler_test

import (
	"testing"

	root "prescreen.local/ps-6d89063d8b"
	core "prescreen.local/ps-6d89063d8b/autoscaler"
)

func TestRootReexportsCoreAPI(t *testing.T) {
	cluster := root.Cluster{NodeGroups: []root.NodeGroup{{
		Name:    "pool",
		MaxSize: 2,
		Template: root.NodeTemplate{
			Allocatable: root.Resources{CPU: 2, Memory: 4},
		},
	}}}
	pending := []root.Pod{{Name: "p", Namespace: "default", Requests: root.Resources{CPU: 1, Memory: 2}}}

	plan, err := root.PlanScaleUp(cluster, pending, root.ScaleUpOptions{Expander: root.ExpanderOptimal})
	if err != nil {
		t.Fatal(err)
	}
	if !plan.Feasible || plan.NodesToAdd != 1 || plan.NodeGroup != "pool" {
		t.Fatalf("root plan = %+v", plan)
	}

	corePlan, err := core.PlanScaleUp(cluster, pending, core.ScaleUpOptions{Expander: core.ExpanderOptimal})
	if err != nil {
		t.Fatal(err)
	}
	if corePlan.NodesToAdd != plan.NodesToAdd || corePlan.NodeGroup != plan.NodeGroup {
		t.Fatalf("core plan differs: %+v vs %+v", corePlan, plan)
	}
}
