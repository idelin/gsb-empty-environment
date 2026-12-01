package chaos_test

import (
	"context"
	"fmt"
	"time"

	"prescreen.local/ps-4186be676a/chaos"
)

// ExampleEngine_Run shows the minimal importable usage: build a catalog and
// hook, configure hard fences, run a declarative plan, then inspect the
// auditable result and hash-chained ledger.
func ExampleEngine_Run() {
	catalog := chaos.NewMemoryCatalog(chaos.Target{
		ID:          "node-1",
		Service:     "api",
		AZ:          "az-a",
		FaultDomain: "node-1",
		Labels:      map[string]string{"tier": "web"},
	})

	// HookFunc is the integration point for real inject/rollback agents.
	engine, err := chaos.NewEngine(catalog, chaos.HookFunc{},
		chaos.WithGuardrails(chaos.GuardrailConfig{
			MaxBlastRadiusPercent: 100,
			MaxAZsPerService:      1,
		}),
	)
	if err != nil {
		panic(err)
	}

	plan := chaos.Plan{
		ID:       "example-latency",
		Name:     "add 200ms latency to node-1 for 5ms",
		Selector: chaos.Selector{IDs: []string{"node-1"}},
		Actions:  []chaos.Action{{Type: chaos.ActionLatency, Params: map[string]string{"latency_ms": "200"}}},
		Duration: 5 * time.Millisecond,
	}

	result, err := engine.Run(context.Background(), plan)
	if err != nil {
		panic(err)
	}

	fmt.Println(result.Status)
	fmt.Println(len(result.Rollbacks))
	fmt.Println(result.Ledger.Verify() == nil)
	// Output:
	// completed
	// 1
	// true
}
