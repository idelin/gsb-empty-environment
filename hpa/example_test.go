package hpa_test

import (
	"fmt"
	"time"

	"prescreen.local/ps-87254c03df/hpa"
)

func ExampleEngine_Decide() {
	engine, err := hpa.NewEngine(hpa.Config{
		MinReplicas: 1,
		MaxReplicas: 10,
		Behavior:    &hpa.Behavior{}, // no stabilization window, no rate limit
	})
	if err != nil {
		panic(err)
	}

	pods := []hpa.Pod{
		{Name: "api-0", Phase: hpa.PodRunning, Ready: true},
		{Name: "api-1", Phase: hpa.PodRunning, Ready: true},
	}
	cpu := hpa.Metric{
		Spec:      hpa.ResourceUtilization("cpu", 50),
		PodValues: map[string]float64{"api-0": 100, "api-1": 100},
		Requests:  map[string]float64{"api-0": 100, "api-1": 100},
	}

	decision, err := engine.Decide(hpa.Request{
		Now:             time.Date(2026, 11, 29, 12, 0, 0, 0, time.UTC),
		CurrentReplicas: 2,
		Pods:            pods,
		Metrics:         []hpa.Metric{cpu},
	})
	if err != nil {
		panic(err)
	}

	fmt.Println(decision.Direction, decision.DesiredReplicas)
	// Output: up 4
}
