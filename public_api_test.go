package xdsbalancer_test

import (
	"testing"

	xds "prescreen.local/ps-269746abfc"
)

func TestPublicImportAndBasicRoute(t *testing.T) {
	balancer, err := xds.NewBalancer(xds.HierarchicalConfig{
		Priorities: []xds.PriorityConfig{
			{
				Name: "P0",
				WeightedTargets: []xds.WeightedTargetConfig{
					{
						Name: "T0",
						Localities: []xds.LocalityConfig{
							{
								Name: "L0",
								Endpoints: []xds.Endpoint{
									{ID: "e0", Address: "127.0.0.1:9000"},
								},
							},
						},
					},
				},
			},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	result, err := balancer.Pick("key")
	if err != nil {
		t.Fatal(err)
	}
	if result.Endpoint.ID != "e0" {
		t.Fatalf("endpoint = %q, want e0", result.Endpoint.ID)
	}
	plan := balancer.Plan()
	if len(plan) != 1 || plan[0].TotalFraction != 1 {
		t.Fatalf("plan = %+v, want one fully healthy priority", plan)
	}
}
