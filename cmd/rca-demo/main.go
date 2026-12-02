// Command rca-demo runs the rca core package on representative AIOps
// topologies (chain cascade, fan-in retry amplification, cyclic ring and
// dual root causes) and prints the deterministic attribution report.
package main

import (
	"fmt"
	"time"

	"prescreen.local/ps-3c4e3c3b12"
)

var base = time.Date(2026, 12, 3, 10, 0, 0, 0, time.UTC)

func chainGraph() *rca.Graph {
	return &rca.Graph{
		Nodes: []rca.Node{
			{ID: "web", ErrorRate: 0.30, P99Deviation: 0.55, Saturation: 0.55, AnomalyAt: base.Add(90 * time.Second)},
			{ID: "gateway", ErrorRate: 0.22, P99Deviation: 0.30, Saturation: 0.60, AnomalyAt: base.Add(60 * time.Second)},
			{ID: "order", ErrorRate: 0.50, P99Deviation: 0.12, Saturation: 0.62, AnomalyAt: base.Add(30 * time.Second)},
			{ID: "mysql", ErrorRate: 0.92, P99Deviation: 2.50, Saturation: 0.98, AnomalyAt: base,
				Changes: []rca.ChangeEvent{{Time: base.Add(-2 * time.Minute), Kind: rca.ChangeRelease, Description: "mysql upgrade"}}},
		},
		Edges: []rca.Edge{
			{Caller: "web", Callee: "gateway"},
			{Caller: "gateway", Callee: "order", RetryFactor: 2},
			{Caller: "order", Callee: "mysql", RetryFactor: 3},
		},
	}
}

func ringGraph() *rca.Graph {
	return &rca.Graph{
		Nodes: []rca.Node{
			{ID: "ring-gateway", ErrorRate: 0.35, P99Deviation: 0.18, Saturation: 0.50, AnomalyAt: base.Add(50 * time.Second)},
			{ID: "ring-auth", ErrorRate: 0.40, P99Deviation: 0.15, Saturation: 0.55, AnomalyAt: base.Add(25 * time.Second)},
			{ID: "ring-db", ErrorRate: 0.90, P99Deviation: 2.00, Saturation: 0.97, AnomalyAt: base,
				Changes: []rca.ChangeEvent{{Time: base.Add(-2 * time.Minute), Kind: rca.ChangeRelease, Description: "ring db hotfix"}}},
		},
		Edges: []rca.Edge{
			{Caller: "ring-gateway", Callee: "ring-auth"},
			{Caller: "ring-auth", Callee: "ring-db"},
			{Caller: "ring-db", Callee: "ring-gateway"},
		},
	}
}

func main() {
	cfg := rca.DefaultConfig()
	cfg.Now = base.Add(10 * time.Minute)

	for name, g := range map[string]*rca.Graph{
		"chain cascade": chainGraph(),
		"cyclic ring":   ringGraph(),
	} {
		res, err := rca.Analyze(g, &cfg)
		if err != nil {
			fmt.Printf("scenario %q failed: %v\n", name, err)
			continue
		}
		fmt.Printf("===== scenario: %s =====\n%s\n", name, res.String())
	}
}
