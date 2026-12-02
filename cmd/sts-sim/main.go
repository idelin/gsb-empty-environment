// Command sts-sim runs the StatefulSet reconcile simulation suite:
// multi-stage scaling, dynamic Partition sliding, maxUnavailable concurrency,
// OnDelete updates, bad-version rollback, replica fault injection and PVC
// retention lifecycle. It prints one line per invariant check and exits
// non-zero if any check fails.
package main

import (
	"fmt"
	"os"

	"prescreen.local/ps-187ff48e74/sim"
)

func main() {
	reports := sim.RunAllScenarios()
	failedChecks := 0
	totalChecks := 0

	fmt.Println("StatefulSet Reconcile State Machine — Simulation Verification")
	fmt.Println("Module: prescreen.local/ps-187ff48e74/statefulset (stdlib only)")

	for _, report := range reports {
		fmt.Printf("\n=== %s ===\n", report.Name)
		for _, check := range report.Checks {
			totalChecks++
			if check.OK {
				fmt.Printf("  PASS  %s\n", check.Name)
			} else {
				failedChecks++
				fmt.Printf("  FAIL  %s — %s\n", check.Name, check.Detail)
			}
		}
		status := "OK"
		if !report.OK {
			status = "FAILED"
		}
		fmt.Printf("  -> scenario %s (%d ticks, %d checks)\n", status, len(report.Ticks), len(report.Checks))
	}

	fmt.Printf("\nSummary: %d scenarios, %d checks, %d failed\n", len(reports), totalChecks, failedChecks)
	if failedChecks > 0 {
		fmt.Println("SIMULATION RESULT: FAIL")
		os.Exit(1)
	}
	fmt.Println("SIMULATION RESULT: PASS — ordering invariants and PVC lifecycle verified")
}
