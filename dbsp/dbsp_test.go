package dbsp_test

import (
	"strings"
	"testing"

	"prescreen.local/ps-a75378464b/dbsp"
)

func TestZSetWeightArithmeticAndZeroElimination(t *testing.T) {
	withZero := dbsp.ZSet[string]{"present": 1, "explicitZero": 0}
	withoutZero := dbsp.ZSet[string]{"present": 1}
	if !withZero.Equal(withoutZero) {
		t.Fatal("Equal should treat explicit zero weights as absent")
	}
	if got := withZero.Len(); got != 1 {
		t.Fatalf("Len should count nonzero entries only, got %d", got)
	}

	z := dbsp.NewZSet[string]()
	z.Add("inserted", 2)
	z.Add("deleted", -1)
	z.Add("inserted", -1)

	if got, want := z.Weight("inserted"), 1; got != want {
		t.Fatalf("inserted weight = %d, want %d", got, want)
	}
	if got, want := z.Len(), 2; got != want {
		t.Fatalf("Len = %d, want %d", got, want)
	}

	z.Add("inserted", -1)
	if _, ok := z["inserted"]; ok {
		t.Fatal("zero-weight key was not eliminated")
	}

	clone := z.Clone()
	clone.Add("deleted", 1)
	if z.Weight("deleted") != -1 {
		t.Fatal("Clone did not copy the Z-set map")
	}
	if clone.Len() != 0 {
		t.Fatalf("merged clone should eliminate deleted, got %s", clone.String())
	}

	negated := z.Negate()
	if !negated.Equal(dbsp.ZSet[string]{"deleted": 1}) {
		t.Fatalf("Negate = %s", negated.String())
	}
}

func TestZSetHelpersAndTableAccessors(t *testing.T) {
	z := dbsp.NewZSet[string]()
	z.AddEntry(dbsp.Entry[string]{Value: "b", Weight: 2})
	z.Add("a", 3)

	if got, want := z.TotalWeight(), 5; got != want {
		t.Fatalf("TotalWeight = %d, want %d", got, want)
	}

	sorted := dbsp.SortedEntries(z)
	if len(sorted) != 2 || sorted[0].Value != "a" || sorted[0].Weight != 3 ||
		sorted[1].Value != "b" || sorted[1].Weight != 2 {
		t.Fatalf("SortedEntries = %+v", sorted)
	}

	z["stale"] = 0
	z.Normalize()
	if _, ok := z["stale"]; ok {
		t.Fatal("Normalize did not remove explicit zero entry")
	}

	doubled := z.Mul(2)
	if !doubled.Equal(dbsp.ZSet[string]{"a": 6, "b": 4}) {
		t.Fatalf("Mul = %s", doubled.String())
	}
	if z.Weight("a") != 3 {
		t.Fatal("Mul mutated the receiver")
	}

	merged := dbsp.MergeZSet(z, dbsp.ZSet[string]{"a": -1})
	if !merged.Equal(dbsp.ZSet[string]{"a": 2, "b": 2}) {
		t.Fatalf("MergeZSet = %s", merged.String())
	}
	if z.String() == "" || !strings.Contains(z.String(), "a") {
		t.Fatalf("String diagnostic = %q", z.String())
	}

	table := dbsp.NewTable[int]()
	table.Apply(dbsp.ZSet[int]{1: 2})
	if table.Weight(1) != 2 {
		t.Fatalf("Table.Weight = %d, want 2", table.Weight(1))
	}
	table.Delete(1)
	if !table.Current().Equal(dbsp.ZSet[int]{1: 1}) {
		t.Fatalf("table after delete = %s", table.Current().String())
	}
}

func TestDistinctEmitsOnlyPresenceBoundaries(t *testing.T) {
	distinct := dbsp.NewDistinct[string]()

	got := distinct.Step(dbsp.ZSet[string]{"x": 2})
	assertZSetEqual(t, got, dbsp.ZSet[string]{"x": 1}, "initial distinct insertion")

	got = distinct.Step(dbsp.ZSet[string]{"x": -1})
	if got.Len() != 0 {
		t.Fatalf("non-boundary multiplicity change emitted %s", got.String())
	}

	got = distinct.Step(dbsp.ZSet[string]{"x": -1})
	assertZSetEqual(t, got, dbsp.ZSet[string]{"x": -1}, "distinct deletion boundary")
	assertZSetEqual(t, distinct.Current(), dbsp.ZSet[string]{}, "empty distinct state")

	got = distinct.Step(dbsp.ZSet[string]{"x": 1})
	assertZSetEqual(t, got, dbsp.ZSet[string]{"x": 1}, "distinct reinsertion boundary")
}

type joinLeftRow struct {
	Key string
	ID  string
}

type joinRightRow struct {
	Key string
	ID  string
}

type joinOutputRow struct {
	Left  string
	Right string
}

func TestJoinSameBatchCrossTermAndNegativeCross(t *testing.T) {
	left1 := joinLeftRow{Key: "k", ID: "l1"}
	left2 := joinLeftRow{Key: "k", ID: "l2"}
	right1 := joinRightRow{Key: "k", ID: "r1"}
	right2 := joinRightRow{Key: "k", ID: "r2"}

	join := dbsp.NewJoin(
		func(row joinLeftRow) string { return row.Key },
		func(row joinRightRow) string { return row.Key },
		func(left joinLeftRow, right joinRightRow) joinOutputRow {
			return joinOutputRow{Left: left.ID, Right: right.ID}
		},
	)

	accumulated := dbsp.NewZSet[joinOutputRow]()
	accumulated.AddAll(join.Apply(dbsp.ZSet[joinLeftRow]{left1: 1}, nil))
	accumulated.AddAll(join.Apply(nil, dbsp.ZSet[joinRightRow]{right1: 1}))
	assertZSetEqual(
		t, accumulated,
		dbsp.ZSet[joinOutputRow]{{Left: "l1", Right: "r1"}: 1},
		"initial join",
	)

	addDelta := join.Apply(
		dbsp.ZSet[joinLeftRow]{left2: 1},
		dbsp.ZSet[joinRightRow]{right2: 1},
	)
	wantAddDelta := dbsp.ZSet[joinOutputRow]{
		{Left: "l2", Right: "r1"}: 1, // ΔA ⋈ B_prev
		{Left: "l1", Right: "r2"}: 1, // A_prev ⋈ ΔB
		{Left: "l2", Right: "r2"}: 1, // ΔA ⋈ ΔB
	}
	assertZSetEqual(t, addDelta, wantAddDelta, "simultaneous addition formula")
	accumulated.AddAll(addDelta)

	wantAll := dbsp.JoinZSet(
		dbsp.ZSet[joinLeftRow]{left1: 1, left2: 1},
		dbsp.ZSet[joinRightRow]{right1: 1, right2: 1},
		func(row joinLeftRow) string { return row.Key },
		func(row joinRightRow) string { return row.Key },
		func(left joinLeftRow, right joinRightRow) joinOutputRow {
			return joinOutputRow{Left: left.ID, Right: right.ID}
		},
	)
	assertZSetEqual(t, accumulated, wantAll, "accumulated join after additions")
	assertZSetEqual(t, join.Current(), wantAll, "join state after additions")

	deleteDelta := join.Apply(
		dbsp.ZSet[joinLeftRow]{left1: -1},
		dbsp.ZSet[joinRightRow]{right1: -1},
	)
	wantDeleteDelta := dbsp.ZSet[joinOutputRow]{
		{Left: "l1", Right: "r1"}: -1, // two previous-state terms plus positive cross sign
		{Left: "l1", Right: "r2"}: -1,
		{Left: "l2", Right: "r1"}: -1,
	}
	assertZSetEqual(t, deleteDelta, wantDeleteDelta, "simultaneous deletion formula")
	accumulated.AddAll(deleteDelta)

	wantRemaining := dbsp.ZSet[joinOutputRow]{{Left: "l2", Right: "r2"}: 1}
	assertZSetEqual(t, accumulated, wantRemaining, "accumulated join after paired deletion")
	assertZSetEqual(t, join.Current(), wantRemaining, "join state after paired deletion")
	assertZSetEqual(t, join.LeftCurrent(), dbsp.ZSet[joinLeftRow]{left2: 1}, "join left current")
	assertZSetEqual(t, join.RightCurrent(), dbsp.ZSet[joinRightRow]{right2: 1}, "join right current")
}

type aggregateScoreRow struct {
	Group string
	Score int
}

func TestMinDeletesCurrentExtremumAndFallsBack(t *testing.T) {
	minimum := dbsp.NewMinBy(
		func(row aggregateScoreRow) string { return row.Group },
		func(row aggregateScoreRow) int { return row.Score },
	)

	output := minimum.Step(dbsp.ZSet[aggregateScoreRow]{
		{Group: "g", Score: 3}: 2,
		{Group: "g", Score: 5}: 1,
	})
	assertZSetEqual(t, output, dbsp.ZSet[dbsp.ExtremeRow[string, int]]{
		{Group: "g", Value: 3}: 1,
	}, "min initial")

	output = minimum.Step(dbsp.ZSet[aggregateScoreRow]{{Group: "g", Score: 3}: -1})
	if output.Len() != 0 {
		t.Fatalf("min unchanged while duplicate remains, got %s", output.String())
	}

	output = minimum.Step(dbsp.ZSet[aggregateScoreRow]{{Group: "g", Score: 3}: -1})
	assertZSetEqual(t, output, dbsp.ZSet[dbsp.ExtremeRow[string, int]]{
		{Group: "g", Value: 3}: -1,
		{Group: "g", Value: 5}: 1,
	}, "min fallback")

	output = minimum.Step(dbsp.ZSet[aggregateScoreRow]{{Group: "g", Score: 5}: -1})
	assertZSetEqual(t, output, dbsp.ZSet[dbsp.ExtremeRow[string, int]]{
		{Group: "g", Value: 5}: -1,
	}, "min group removal")
	if minimum.Current().Len() != 0 {
		t.Fatalf("empty min group retained: %s", minimum.Current().String())
	}
}

func TestMaxDeletesCurrentExtremumAndFallsBack(t *testing.T) {
	maximum := dbsp.NewMaxBy(
		func(row aggregateScoreRow) string { return row.Group },
		func(row aggregateScoreRow) int { return row.Score },
	)

	maximum.Step(dbsp.ZSet[aggregateScoreRow]{
		{Group: "g", Score: 1}: 1,
		{Group: "g", Score: 4}: 2,
	})

	output := maximum.Step(dbsp.ZSet[aggregateScoreRow]{{Group: "g", Score: 4}: -1})
	if output.Len() != 0 {
		t.Fatalf("max unchanged while duplicate remains, got %s", output.String())
	}

	output = maximum.Step(dbsp.ZSet[aggregateScoreRow]{{Group: "g", Score: 4}: -1})
	assertZSetEqual(t, output, dbsp.ZSet[dbsp.ExtremeRow[string, int]]{
		{Group: "g", Value: 4}: -1,
		{Group: "g", Value: 1}: 1,
	}, "max fallback")

	output = maximum.Step(dbsp.ZSet[aggregateScoreRow]{{Group: "g", Score: 1}: -1})
	assertZSetEqual(t, output, dbsp.ZSet[dbsp.ExtremeRow[string, int]]{
		{Group: "g", Value: 1}: -1,
	}, "max group removal")
}

func TestSumRetainsZeroGroupAndCountUpdateIsBatchNet(t *testing.T) {
	sum := dbsp.NewSumBy(
		func(row aggregateScoreRow) string { return row.Group },
		func(row aggregateScoreRow) int { return row.Score },
	)

	output := sum.Step(dbsp.ZSet[aggregateScoreRow]{
		{Group: "g", Score: 5}:  1,
		{Group: "g", Score: -5}: 1,
	})
	assertZSetEqual(t, output, dbsp.ZSet[dbsp.SumRow[string, int]]{
		{Group: "g", Sum: 0}: 1,
	}, "zero sum group is still present")

	output = sum.Step(dbsp.ZSet[aggregateScoreRow]{
		{Group: "g", Score: 5}:  -1,
		{Group: "g", Score: -5}: -1,
	})
	assertZSetEqual(t, output, dbsp.ZSet[dbsp.SumRow[string, int]]{
		{Group: "g", Sum: 0}: -1,
	}, "zero sum empty group removal")

	count := dbsp.NewCountBy(func(row aggregateScoreRow) string { return row.Group })
	count.Step(dbsp.ZSet[aggregateScoreRow]{{Group: "g", Score: 1}: 1})

	// One row changes identity but the grouped COUNT net change is zero.
	countOutput := count.Step(dbsp.ZSet[aggregateScoreRow]{
		{Group: "g", Score: 1}: -1,
		{Group: "g", Score: 2}: 1,
	})
	if countOutput.Len() != 0 {
		t.Fatalf("count should not change after same-group row replacement: %s", countOutput.String())
	}

	countOutput = count.Step(dbsp.ZSet[aggregateScoreRow]{{Group: "g", Score: 2}: -1})
	assertZSetEqual(t, countOutput, dbsp.ZSet[dbsp.CountRow[string]]{
		{Group: "g", Count: 1}: -1,
	}, "count group empty elimination")
}

func TestComposeAndPipelineAccumulateDeltas(t *testing.T) {
	filterEven := dbsp.NewFilter(func(value int) bool { return value%2 == 0 })
	double := dbsp.NewProject(func(value int) int { return value * 2 })
	composed := dbsp.Compose(filterEven, double)
	pipeline := dbsp.NewPipeline(composed)

	output := pipeline.Step(dbsp.ZSet[int]{2: 1, 3: 1, 4: -1})
	assertZSetEqual(t, output, dbsp.ZSet[int]{4: 1, 8: -1}, "composed update delta")

	output = pipeline.Step(dbsp.ZSet[int]{2: 1, 4: 1})
	assertZSetEqual(t, output, dbsp.ZSet[int]{4: 1, 8: 1}, "second composed delta")

	assertZSetEqual(t, pipeline.Current(), dbsp.ZSet[int]{4: 2}, "pipeline accumulation cancels opposite weights")
}
