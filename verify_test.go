package zero3

import (
	"math"
	"testing"
)

func TestDPNumericalConservationWithUnevenShards(t *testing.T) {
	specs := []ParamSpec{
		{Name: "x", Numel: 5},
		{Name: "y", Numel: 2},
		{Name: "z", Numel: 7},
	}
	cfg := Config{
		DataParallelSize:     3,
		GradAccumSteps:       2,
		OverlapComm:          true,
		AsyncReduce:          true,
		ReduceBucketElements: 4,
		PrefetchBucketSize:   4,
		MaxLiveParameters:    64,
	}

	steps := make([][]Gradients, cfg.GradAccumSteps)
	for micro := 0; micro < cfg.GradAccumSteps; micro++ {
		steps[micro] = make([]Gradients, cfg.DataParallelSize)
		for rank := 0; rank < cfg.DataParallelSize; rank++ {
			rankGrads := make(Gradients, len(specs))
			for pi, spec := range specs {
				grad := make([]float64, spec.Numel)
				for i := range grad {
					grad[i] = float64((rank+1)*1000 + (micro+1)*100 + pi*10 + i)
				}
				rankGrads[spec.Name] = grad
			}
			steps[micro][rank] = rankGrads
		}
	}

	report, err := RunDPAccumulation(cfg, specs, steps)
	if err != nil {
		t.Fatalf("verification: %v (report %s)", err, report)
	}
	if !report.OK() {
		t.Fatalf("report not OK: %s", report)
	}
	if !report.AllNotAvailable {
		t.Fatal("step ended with a live full parameter")
	}
	if report.MaxAbsDiff != 0 {
		t.Fatalf("non-exact conservation: %g", report.MaxAbsDiff)
	}
	if report.MicroSteps != cfg.GradAccumSteps {
		t.Fatalf("micro steps: got %d want %d", report.MicroSteps, cfg.GradAccumSteps)
	}
}

func TestRunDPStepSingleStep(t *testing.T) {
	specs := []ParamSpec{{Name: "w", Numel: 4}, {Name: "b", Numel: 1}}
	perRank := []Gradients{
		{"w": {1, 2, 3, 4}, "b": {5}},
		{"w": {10, 20, 30, 40}, "b": {50}},
	}
	report, err := RunDPStep(Config{DataParallelSize: 2, PrefetchBucketSize: 4}, specs, perRank)
	if err != nil {
		t.Fatal(err)
	}
	if !report.OK() || report.MaxAbsDiff != 0 {
		t.Fatalf("bad report: %s", report)
	}
}

func TestManualDPVerifyAgainstBaseline(t *testing.T) {
	specs := []ParamSpec{{Name: "p", Numel: 6}}
	g, err := NewDPGradientGroup(Config{
		DataParallelSize:     2,
		ReduceBucketElements: 2,
	}, specs)
	if err != nil {
		t.Fatal(err)
	}
	a := []float64{1, 2, 3, 4, 5, 6}
	b := []float64{10, 20, 30, 40, 50, 60}
	if err := g.AddGradient(0, "p", a); err != nil {
		t.Fatal(err)
	}
	if err := g.AddGradient(1, "p", b); err != nil {
		t.Fatal(err)
	}
	if err := g.Flush(); err != nil {
		t.Fatal(err)
	}
	baseline := Gradients{"p": {
		a[0] + b[0], a[1] + b[1], a[2] + b[2],
		a[3] + b[3], a[4] + b[4], a[5] + b[5],
	}}
	report, err := g.VerifyAgainst(baseline)
	if err != nil {
		t.Fatal(err)
	}
	if math.Abs(report.MaxAbsDiff) != 0 {
		t.Fatalf("max diff: %g", report.MaxAbsDiff)
	}
}

func TestDPGradientRollback(t *testing.T) {
	specs := []ParamSpec{{Name: "a", Numel: 3}}
	g, err := NewDPGradientGroup(Config{
		DataParallelSize: 2,
	}, specs)
	if err != nil {
		t.Fatal(err)
	}
	if err := g.AddAll(Gradients{"a": {1, 2, 3}}); err != nil {
		t.Fatal(err)
	}
	g.Rollback()
	for rank, m := range g.Managers() {
		if m.HasPending() {
			t.Fatalf("rank %d still has pending gradient state", rank)
		}
		if m.LastStepValid() {
			t.Fatalf("rank %d retained a completed-step snapshot after rollback", rank)
		}
	}
	if err := g.AddAll(Gradients{"a": {4, 5, 6}}); err != nil {
		t.Fatal(err)
	}
	if err := g.Flush(); err != nil {
		t.Fatal(err)
	}
	if _, err := g.Verify(); err != nil {
		t.Fatal(err)
	}
}

func TestMultipleOptimizerStepsReuseGroup(t *testing.T) {
	specs := []ParamSpec{{Name: "p", Numel: 3}}
	g, err := NewDPGradientGroup(Config{
		DataParallelSize:     2,
		ReduceBucketElements: 2,
		OverlapComm:          true,
		AsyncReduce:          true,
	}, specs)
	if err != nil {
		t.Fatal(err)
	}
	for step := 0; step < 3; step++ {
		perRank := []Gradients{
			{"p": {float64(step*10 + 1), float64(step*10 + 2), float64(step*10 + 3)}},
			{"p": {float64(step*10 + 4), float64(step*10 + 5), float64(step*10 + 6)}},
		}
		if _, err := g.RunStep(perRank); err != nil {
			t.Fatal(err)
		}
		g.Wait()
		report, err := g.Verify()
		if err != nil {
			t.Fatal(err)
		}
		if !report.OK() || report.MaxAbsDiff != 0 {
			t.Fatalf("step %d: %s", step, report)
		}
	}
}

func TestPerRankManagerEndMicroStep(t *testing.T) {
	specs := []ParamSpec{{Name: "p", Numel: 4}}
	g, err := NewDPGradientGroup(Config{
		DataParallelSize:     2,
		GradAccumSteps:       2,
		ReduceBucketElements: 2,
		OverlapComm:          true,
		AsyncReduce:          false,
	}, specs)
	if err != nil {
		t.Fatal(err)
	}
	for micro := 0; micro < 2; micro++ {
		if err := g.AddGradient(0, "p", []float64{1, 2, 3, 4}); err != nil {
			t.Fatal(err)
		}
		if err := g.AddGradient(1, "p", []float64{10, 20, 30, 40}); err != nil {
			t.Fatal(err)
		}
		for rank, m := range g.Managers() {
			if err := m.EndMicroStep(); err != nil {
				t.Fatalf("rank %d: %v", rank, err)
			}
		}
	}
	report, err := g.Verify()
	if err != nil {
		t.Fatal(err)
	}
	if !report.OK() || report.MicroSteps != 2 {
		t.Fatalf("bad report: %s", report)
	}
}
