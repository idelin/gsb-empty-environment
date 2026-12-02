package sim_test

import (
	"testing"

	"prescreen.local/ps-187ff48e74/sim"
	"prescreen.local/ps-187ff48e74/statefulset"
)

var _ statefulset.Store = (*sim.Cluster)(nil)

func assertReportOK(t *testing.T, report *sim.Report) {
	t.Helper()
	if report.OK {
		return
	}
	for _, check := range report.Checks {
		if !check.OK {
			t.Errorf("FAIL %s: %s", check.Name, check.Detail)
		}
	}
}

// TestSimulationSuite runs every verified scenario as a subtest. The scenario
// reports encode the ordering and PVC lifecycle invariants from the task.
func TestSimulationSuite(t *testing.T) {
	reports := sim.RunAllScenarios()
	if len(reports) != 14 {
		t.Fatalf("expected 14 scenarios, got %d", len(reports))
	}
	for _, report := range reports {
		report := report
		t.Run(report.Name, func(t *testing.T) {
			assertReportOK(t, report)
		})
	}
}

func TestScaleRetainScenario(t *testing.T) {
	assertReportOK(t, sim.RunScaleRetainScenario())
}

func TestScaleDeletePVCScenario(t *testing.T) {
	assertReportOK(t, sim.RunScaleDeletePVCScenario())
}

func TestPartitionSlidingScenario(t *testing.T) {
	assertReportOK(t, sim.RunPartitionSlidingScenario())
}

func TestStrictRolloutGateScenario(t *testing.T) {
	assertReportOK(t, sim.RunStrictRolloutGateScenario())
}

func TestMaxUnavailableScenario(t *testing.T) {
	assertReportOK(t, sim.RunMaxUnavailableScenario())
}

func TestOrderedMaxUnavailableScenario(t *testing.T) {
	assertReportOK(t, sim.RunOrderedMaxUnavailableScenario())
}

func TestParallelUnboundedScenario(t *testing.T) {
	assertReportOK(t, sim.RunParallelUnboundedScenario())
}

func TestOnDeleteScenario(t *testing.T) {
	assertReportOK(t, sim.RunOnDeleteScenario())
}

func TestRollbackCanaryScenario(t *testing.T) {
	assertReportOK(t, sim.RunRollbackCanaryScenario())
}

func TestRollbackGateBlockScenario(t *testing.T) {
	assertReportOK(t, sim.RunRollbackGateBlockScenario())
}

func TestCrashLoopScenario(t *testing.T) {
	assertReportOK(t, sim.RunCrashLoopScenario())
}

func TestDeletionRetainScenario(t *testing.T) {
	assertReportOK(t, sim.RunDeletionRetainScenario())
}

func TestDeletionDeleteScenario(t *testing.T) {
	assertReportOK(t, sim.RunDeletionDeleteScenario())
}

func TestPartitionMaxUnavailableScenario(t *testing.T) {
	assertReportOK(t, sim.RunPartitionMaxUnavailableScenario())
}

// TestParallelBurstScaleAndDelete checks that the Parallel policy creates
// all missing replicas in one ascending wave and drains all replicas in one
// descending wave on StatefulSet deletion.
func TestParallelBurstScaleAndDelete(t *testing.T) {
	spec := statefulset.Spec{
		Name:     "parallel-burst",
		Replicas: 0,
		Policy:   statefulset.Parallel,
		Update: statefulset.UpdateStrategy{
			Mode:          statefulset.RollingUpdateMode,
			RollingUpdate: statefulset.RollingUpdateSpec{Partition: ptr(0)},
		},
		Retention: statefulset.PVCRetentionPolicy{
			WhenScaled:  statefulset.RetainPVC,
			WhenDeleted: statefulset.RetainPVC,
		},
		Template:        statefulset.Template{Image: "pb:v1", Version: "v1"},
		StuckAfterTicks: 5,
	}
	driver := sim.MustNewDriver(spec)

	if err := driver.R.UpdateSpec(func(s *statefulset.Spec) { s.Replicas = 3 }); err != nil {
		t.Fatal(err)
	}
	if !driver.WaitReady(3, 80) {
		t.Fatal("parallel scale-up did not converge")
	}

	var createWave []int
	for _, tick := range driver.Ticks {
		if ordinals := statefulset.OrdinalsOf(tick.Actions, statefulset.ActionCreatePod, ""); len(ordinals) > 0 {
			createWave = ordinals
			break
		}
	}
	if !statefulset.IntsEqual(createWave, []int{0, 1, 2}) {
		t.Fatalf("parallel create wave = %v, want [0 1 2] in one pass", createWave)
	}

	cutoff := driver.Cutoff()
	driver.R.DeleteStatefulSet()
	if !driver.WaitUntil(func() bool { return driver.R.Status().DeletionComplete }, 80) {
		t.Fatal("parallel deletion did not complete")
	}
	stage := driver.TraceSince(cutoff)
	deletes := statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonDeleteSTS)
	if !statefulset.IntsEqual(deletes, []int{2, 1, 0}) {
		t.Fatalf("parallel deletion order = %v, want [2 1 0]", deletes)
	}
	waveTicks := 0
	for _, tick := range driver.Ticks {
		count := 0
		for _, action := range tick.Actions {
			if action.Kind == statefulset.ActionDeletePod && action.Reason == statefulset.ReasonDeleteSTS {
				count++
			}
		}
		if count == 3 {
			waveTicks++
		}
	}
	if waveTicks != 1 {
		t.Fatalf("expected exactly one parallel deletion wave of 3, found %d", waveTicks)
	}
	if got := driver.C.PVCOrdinals(); !statefulset.IntsEqual(got, []int{0, 1, 2}) {
		t.Fatalf("whenDeleted=Retain PVCs = %v, want [0 1 2]", got)
	}
}

func ptr(value int) *int { return &value }
