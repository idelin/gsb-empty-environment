package zero3

import "testing"

func TestBucketTailFlushAndOversizedParameter(t *testing.T) {
	m, err := NewGradManager(Config{
		ReduceBucketElements: 2,
		GradAccumSteps:       1,
	}, []ParamSpec{
		{Name: "a", Numel: 1},
		{Name: "b", Numel: 1},
		{Name: "huge", Numel: 5},
		{Name: "tail", Numel: 1},
	})
	if err != nil {
		t.Fatal(err)
	}
	if err := m.AddGradient("a", []float64{1}); err != nil {
		t.Fatal(err)
	}
	if err := m.AddGradient("b", []float64{2}); err != nil {
		t.Fatal(err)
	}
	if err := m.AddGradient("huge", []float64{3, 4, 5, 6, 7}); err != nil {
		t.Fatal(err)
	}
	if err := m.AddGradient("tail", []float64{8}); err != nil {
		t.Fatal(err)
	}

	buckets := m.Buckets()
	if len(buckets) != 3 {
		t.Fatalf("buckets: got %d want 3", len(buckets))
	}
	if !buckets[1].Oversized || len(buckets[1].Params) != 1 {
		t.Fatalf("oversized parameter did not get its own bucket: %#v", buckets[1])
	}
	if err := m.Flush(); err != nil {
		t.Fatal(err)
	}
	if len(m.Buckets()) != 0 {
		t.Fatal("flush did not clear buckets")
	}
	if got := m.LastReduced()["huge"]; !equalFloatSlices(got, []float64{3, 4, 5, 6, 7}) {
		t.Fatalf("huge reduced shard: %v", got)
	}
	if got := m.LastReduced()["tail"]; !equalFloatSlices(got, []float64{8}) {
		t.Fatalf("tail bucket not flushed: %v", got)
	}
}

func TestGradientAccumulationAcrossMicroSteps(t *testing.T) {
	m, err := NewGradManager(Config{
		GradAccumSteps:       2,
		ReduceBucketElements: 8,
	}, []ParamSpec{{Name: "a", Numel: 2}})
	if err != nil {
		t.Fatal(err)
	}
	if err := m.AddGradient("a", []float64{1, 2}); err != nil {
		t.Fatal(err)
	}
	res, err := m.Advance()
	if err != nil {
		t.Fatal(err)
	}
	if res.Final {
		t.Fatal("non-final micro-step was treated as final")
	}
	if m.LastStepValid() {
		t.Fatal("snapshot should not exist before final micro-step")
	}
	if err := m.AddGradient("a", []float64{10, 20}); err != nil {
		t.Fatal(err)
	}
	res, err = m.Advance()
	if err != nil {
		t.Fatal(err)
	}
	if !res.Final {
		t.Fatal("final micro-step not detected")
	}
	if got := m.LastReduced()["a"]; !equalFloatSlices(got, []float64{11, 22}) {
		t.Fatalf("accumulated gradient: %v", got)
	}
	if m.LastMicroSteps() != 2 {
		t.Fatalf("micro steps: %d", m.LastMicroSteps())
	}
}

func TestOverlapCommAsyncFullBucket(t *testing.T) {
	g, err := NewDPGradientGroup(Config{
		DataParallelSize:     2,
		OverlapComm:          true,
		AsyncReduce:          true,
		ReduceBucketElements: 2,
		GradAccumSteps:       2,
	}, []ParamSpec{{Name: "a", Numel: 1}, {Name: "b", Numel: 1}})
	if err != nil {
		t.Fatal(err)
	}
	if err := g.AddRankGradients(0, Gradients{"a": {1}, "b": {2}}); err != nil {
		t.Fatal(err)
	}
	if err := g.AddRankGradients(1, Gradients{"a": {10}, "b": {20}}); err != nil {
		t.Fatal(err)
	}
	res, err := g.Advance()
	if err != nil {
		t.Fatal(err)
	}
	if res.Final {
		t.Fatal("first micro-step should not be final")
	}
	g.Wait()
	if got, _ := g.managers[0].ReducedShard("a"); !equalFloatSlices(got, []float64{11}) {
		t.Fatalf("a shard after overlap reduce: %v", got)
	}
	if got, _ := g.managers[0].ReducedShard("b"); !equalFloatSlices(got, []float64{22}) {
		t.Fatalf("b shard after overlap reduce: %v", got)
	}

	if err := g.AddRankGradients(0, Gradients{"a": {100}, "b": {200}}); err != nil {
		t.Fatal(err)
	}
	if err := g.AddRankGradients(1, Gradients{"a": {1000}, "b": {2000}}); err != nil {
		t.Fatal(err)
	}
	if _, err := g.Advance(); err != nil {
		t.Fatal(err)
	}
	g.Wait()

	// Rank 0 owns element 0 for one-element parameters.
	a0 := g.managers[0].LastReduced()["a"]
	b0 := g.managers[0].LastReduced()["b"]
	if !equalFloatSlices(a0, []float64{1111}) {
		t.Fatalf("a accumulated shard: %v", a0)
	}
	if !equalFloatSlices(b0, []float64{2222}) {
		t.Fatalf("b accumulated shard: %v", b0)
	}
}

func TestFullBucketReducesBeforeMicroStepBoundary(t *testing.T) {
	g, err := NewDPGradientGroup(Config{
		DataParallelSize:     2,
		OverlapComm:          true,
		AsyncReduce:          false,
		ReduceBucketElements: 1,
		GradAccumSteps:       2,
	}, []ParamSpec{{Name: "a", Numel: 1}})
	if err != nil {
		t.Fatal(err)
	}
	if err := g.AddGradient(0, "a", []float64{2}); err != nil {
		t.Fatal(err)
	}
	if _, ok := g.managers[0].ReducedShard("a"); ok {
		t.Fatal("bucket reduced before every rank supplied its contribution")
	}
	if err := g.AddGradient(1, "a", []float64{5}); err != nil {
		t.Fatal(err)
	}
	// The second rank completes the bucket, so overlap_comm triggers the
	// ReduceScatter immediately rather than waiting for EndMicroStep.
	got, ok := g.managers[0].ReducedShard("a")
	if !ok || !equalFloatSlices(got, []float64{7}) {
		t.Fatalf("immediate full-bucket reduction: got=%v ok=%v", got, ok)
	}
}
