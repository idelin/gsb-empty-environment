# HPA v2 Decision Engine

`prescreen.local/ps-dabe5f657a` is a dependency-free Go package that implements
the decision portion of the Kubernetes HorizontalPodAutoscaler v2 controller.
It accepts a current replica count, pod readiness and metric samples, and returns
a deterministic desired replica count.

Implemented behavior:

- Resource utilization and average-value metrics, Pods average-value metrics,
  and External absolute/average metrics.
- Per-metric tolerance gating with the Kubernetes default of `0.1`.
- Readiness-aware per-pod filtering. On scale-up, unready, initializing, stale,
  and missing pod samples are treated conservatively as zero; on scale-down,
  those pods are retained at no less than their target load.
- Maximum arbitration across all metric recommendations.
- Independent scale-up and scale-down stabilization windows. Scale-up uses the
  minimum recent raw recommendation; scale-down uses the maximum.
- `Pods` and `Percent` rate policies with upward rounding, per-policy sliding
  `periodSeconds` windows, and `Max`, `Min`, or `Disabled` selection.
- Final clamping to `[minReplicas, maxReplicas]`.
- A deterministic `ManualClock`/`VirtualClock` for controller tests.

## Usage

```go
package main

import (
	"fmt"
	"time"

	hpa "prescreen.local/ps-dabe5f657a"
)

func main() {
	clock := hpa.NewVirtualClock(time.Unix(1_800_000_000, 0))
	engine, err := hpa.NewEngine(hpa.Config{
		MinReplicas: 2,
		MaxReplicas: 20,
		ScaleDown: hpa.ScalingRules{
			StabilizationWindowSeconds: hpa.Seconds(300),
			Policies: []hpa.ScalingPolicy{
				{Type: hpa.PodsPolicy, Value: 2, PeriodSeconds: 60},
				{Type: hpa.PercentPolicy, Value: 50, PeriodSeconds: 60},
			},
			SelectPolicy: hpa.SelectMin,
		},
	}, hpa.WithClock(clock))
	if err != nil {
		panic(err)
	}

	decision, err := engine.Reconcile(hpa.Input{
		CurrentReplicas: 1,
		Pods: []hpa.PodState{
			{
				Name:      "api-a",
				Phase:     hpa.PhaseRunning,
				Ready:     true,
				StartTime: clock.Now().Add(-time.Hour),
				Usage:     map[string]float64{"cpu": 60},
				Requests:  map[string]float64{"cpu": 100},
			},
		},
		Metrics: []hpa.MetricReading{{
			Spec: hpa.ResourceUtilization("cpu", 50),
		}},
	})
	if err != nil {
		panic(err)
	}

	fmt.Println(decision.DesiredReplicas)
}
```

`Input.Now` can be supplied per call instead of using a clock. Metric and policy
helpers (`CalculateMetricReplicas`, `ApplyScalingPolicies`, and
`LimitReplicas`) are exported for focused tests.

## Verification

```sh
go test ./...
go test -race ./...
go vet ./...
```
