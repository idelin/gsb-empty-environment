package indexsplit_test

import (
	"fmt"
	"reflect"
	"testing"

	"prescreen.local/ps-2ade7621ea"
)

func tripleIndexConfig() indexsplit.IndexConfig {
	return indexsplit.IndexConfig{
		Name:       "ux_partial_key",
		KeyColumns: []string{"k"},
		Predicate:  indexsplit.Eq(indexsplit.Col("f"), indexsplit.IntValue(1)),
	}
}

func tripleBatch() *indexsplit.Batch {
	return &indexsplit.Batch{
		Name:  "three-transaction-interaction",
		Index: tripleIndexConfig(),
		Transactions: []indexsplit.Transaction{
			{
				ID: "activate-A",
				Updates: []indexsplit.Update{
					indexsplit.NewRowUpdate("A", map[string]indexsplit.Value{"f": indexsplit.IntValue(1)}),
				},
			},
			{
				ID: "move-B-key-to-1",
				Updates: []indexsplit.Update{
					indexsplit.NewRowUpdate("B", map[string]indexsplit.Value{"k": indexsplit.IntValue(1)}),
				},
			},
			{
				ID: "activate-B",
				Updates: []indexsplit.Update{
					indexsplit.NewRowUpdate("B", map[string]indexsplit.Value{"f": indexsplit.IntValue(1)}),
				},
			},
		},
	}
}

func tripleInitialTable() indexsplit.Table {
	return indexsplit.Table{
		"A": {"k": indexsplit.IntValue(1), "f": indexsplit.IntValue(0)},
		"B": {"k": indexsplit.IntValue(2), "f": indexsplit.IntValue(0)},
		"C": {"k": indexsplit.IntValue(1), "f": indexsplit.NullValue()},
	}
}

func mustReference(t *testing.T, batch *indexsplit.Batch, candidates ...indexsplit.CandidateTable) *indexsplit.ReferenceSet {
	t.Helper()
	if len(candidates) == 0 {
		candidates = []indexsplit.CandidateTable{{Name: "initial-0", Rows: tripleInitialTable()}}
	}
	reference, err := indexsplit.NewReference(batch, candidates)
	if err != nil {
		t.Fatalf("NewReference: %v", err)
	}
	return reference
}

func entryByRow(snapshot indexsplit.IndexSnapshot) map[string]indexsplit.Entry {
	result := make(map[string]indexsplit.Entry, len(snapshot.Entries))
	for _, entry := range snapshot.Entries {
		result[entry.RowID] = entry
	}
	return result
}

func TestThreeTransactionInteractionIsExhaustivelyVisible(t *testing.T) {
	batch := tripleBatch()
	table := tripleInitialTable()
	reference := mustReference(t, batch, indexsplit.CandidateTable{Name: "main", Rows: table})

	original := reference.Runs[0]
	wantOutcomes := []indexsplit.Outcome{
		indexsplit.OutcomeCommitted,
		indexsplit.OutcomeCommitted,
		indexsplit.OutcomeConflict,
	}
	for i, want := range wantOutcomes {
		if got := original.Steps[i].Outcome; got != want {
			t.Fatalf("original step %d outcome = %v, want %v", i, got, want)
		}
	}
	if original.Steps[2].Conflict == nil {
		t.Fatal("expected deferred conflict for transaction 2")
	}
	if got := original.Steps[2].Conflict.RowIDs; !reflect.DeepEqual(got, []string{"A", "B"}) {
		t.Fatalf("conflict rows = %v, want [A B]", got)
	}
	if len(original.FinalIndex.Entries) != 1 || original.FinalIndex.Entries[0].RowID != "A" {
		t.Fatalf("final index = %#v, want only A key 1", original.FinalIndex.Entries)
	}
	if key := original.FinalIndex.Entries[0].Key[0]; key.Int != 1 {
		t.Fatalf("final A key = %v, want 1", key)
	}

	badOrders, total, err := indexsplit.ExhaustiveCheck(reference)
	if err != nil {
		t.Fatalf("ExhaustiveCheck: %v", err)
	}
	if total != 6 {
		t.Fatalf("permutations = %d, want 6", total)
	}
	wantBad := [][]int{{0, 2, 1}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}}
	if len(badOrders) != len(wantBad) {
		t.Fatalf("bad orders = %d, want %d: %#v", len(badOrders), len(wantBad), badOrders)
	}
	for i, want := range wantBad {
		if !reflect.DeepEqual(badOrders[i].Order, want) {
			t.Fatalf("bad order %d = %v, want %v", i, badOrders[i].Order, want)
		}
	}

	for _, pair := range [][2]int{{0, 1}, {0, 2}, {1, 2}} {
		pairBatch := &indexsplit.Batch{
			Name:  fmt.Sprintf("pair-%d-%d", pair[0], pair[1]),
			Index: batch.Index,
			Transactions: []indexsplit.Transaction{
				batch.Transactions[pair[0]],
				batch.Transactions[pair[1]],
			},
		}
		pairReference := mustReference(t, pairBatch, indexsplit.CandidateTable{Name: "main", Rows: tripleInitialTable()})
		pairBad, pairTotal, err := indexsplit.ExhaustiveCheck(pairReference)
		if err != nil {
			t.Fatalf("pair %v ExhaustiveCheck: %v", pair, err)
		}
		if pairTotal != 2 || len(pairBad) != 0 {
			t.Fatalf("pair %v has %d bad orders among %d: %#v", pair, len(pairBad), pairTotal, pairBad)
		}
	}
}

func TestOptimalOrdersAndTwoWorkerSplit(t *testing.T) {
	reference := mustReference(t, tripleBatch(), indexsplit.CandidateTable{Name: "main", Rows: tripleInitialTable()})

	minimal, err := indexsplit.SolveMinimalOrder(reference)
	if err != nil {
		t.Fatalf("SolveMinimalOrder: %v", err)
	}
	if minimal.EdgeCount != 2 {
		t.Fatalf("minimal edge count = %d, order %v; want 2", minimal.EdgeCount, minimal.Order.Edges)
	}
	minimalReport, err := indexsplit.VerifyOrder(reference, minimal.Order)
	if err != nil {
		t.Fatalf("VerifyOrder minimal: %v", err)
	}
	if !minimalReport.Valid {
		t.Fatalf("minimal order invalid: %+v", minimalReport.Divergence)
	}

	chain, err := indexsplit.SolveChainOrder(reference)
	if err != nil {
		t.Fatalf("SolveChainOrder: %v", err)
	}
	if chain.EdgeCount != 2 {
		t.Fatalf("chain edge count = %d, want 2; edges %v", chain.EdgeCount, chain.Order.Edges)
	}
	chainReport, err := indexsplit.VerifyOrder(reference, chain.Order)
	if err != nil {
		t.Fatalf("VerifyOrder chain: %v", err)
	}
	if !chainReport.Valid {
		t.Fatalf("chain order invalid: %+v", chainReport.Divergence)
	}

	plan, err := indexsplit.SolveTwoWorker(reference)
	if err != nil {
		t.Fatalf("SolveTwoWorker: %v", err)
	}
	if plan.CrossEdgeCount != 1 {
		t.Fatalf("cross edges = %d (%v), want 1; plan %+v", plan.CrossEdgeCount, plan.CrossEdges, plan)
	}
	wantOrder := []indexsplit.Edge{{From: 0, To: 2}, {From: 1, To: 2}}
	if !reflect.DeepEqual(plan.Order.Edges, wantOrder) {
		t.Fatalf("worker order edges = %v, want %v", plan.Order.Edges, wantOrder)
	}
	switch {
	case reflect.DeepEqual(plan.Assignment, []int{1, 0, 0}):
		wantLocal := []indexsplit.Edge{{From: 1, To: 2}}
		wantCross := []indexsplit.Edge{{From: 0, To: 2}}
		if !reflect.DeepEqual(plan.LocalEdges, wantLocal) || !reflect.DeepEqual(plan.CrossEdges, wantCross) {
			t.Fatalf("mask-1 split local=%v cross=%v", plan.LocalEdges, plan.CrossEdges)
		}
	case reflect.DeepEqual(plan.Assignment, []int{0, 1, 0}):
		wantLocal := []indexsplit.Edge{{From: 0, To: 2}}
		wantCross := []indexsplit.Edge{{From: 1, To: 2}}
		if !reflect.DeepEqual(plan.LocalEdges, wantLocal) || !reflect.DeepEqual(plan.CrossEdges, wantCross) {
			t.Fatalf("mask-2 split local=%v cross=%v", plan.LocalEdges, plan.CrossEdges)
		}
	default:
		t.Fatalf("unexpected assignment %v", plan.Assignment)
	}
	planReport, err := indexsplit.VerifyOrder(reference, plan.Order)
	if err != nil {
		t.Fatalf("VerifyOrder plan: %v", err)
	}
	if !planReport.Valid {
		t.Fatalf("worker plan invalid: %+v", planReport.Divergence)
	}
	if planReport.ExtensionsChecked != 2 {
		t.Fatalf("plan extensions checked = %d, want 2", planReport.ExtensionsChecked)
	}
}

func TestShortestDivergenceReportContainsTableAndIndexChanges(t *testing.T) {
	reference := mustReference(t, tripleBatch(), indexsplit.CandidateTable{Name: "main", Rows: tripleInitialTable()})

	divergence := indexsplit.FindShortestDivergence(reference, indexsplit.Order{})
	if divergence == nil {
		t.Fatal("expected divergence for empty order")
	}
	if divergence.PrefixLength != 1 || divergence.TxIndex != 2 || divergence.Kind != indexsplit.DivergenceOutcome {
		t.Fatalf("unexpected shortest witness: len=%d tx=%d kind=%v prefix=%v",
			divergence.PrefixLength, divergence.TxIndex, divergence.Kind, divergence.Prefix)
	}
	if divergence.Table.Name != "main" {
		t.Fatalf("initial table = %q, want main", divergence.Table.Name)
	}
	if len(divergence.CandidateTrace) != 1 || len(divergence.ReferenceTrace) != 3 {
		t.Fatalf("traces candidate=%d reference=%d", len(divergence.CandidateTrace), len(divergence.ReferenceTrace))
	}
	if len(divergence.PrefixIndexDiff.Added) != 1 || divergence.PrefixIndexDiff.Added[0].RowID != "B" {
		t.Fatalf("candidate prefix index additions = %#v, want B", divergence.PrefixIndexDiff.Added)
	}
	if len(divergence.PrefixIndexDiff.Removed) != 1 || divergence.PrefixIndexDiff.Removed[0].RowID != "A" {
		t.Fatalf("reference-aligned index removals = %#v, want A", divergence.PrefixIndexDiff.Removed)
	}
	report, err := indexsplit.VerifyOrder(reference, indexsplit.Order{})
	if err != nil {
		t.Fatalf("VerifyOrder empty: %v", err)
	}
	if report.Valid || report.Divergence == nil {
		t.Fatalf("empty order report valid=%v divergence=%+v", report.Valid, report.Divergence)
	}
	if report.Divergence.PrefixLength != divergence.PrefixLength || report.Divergence.Table.Name != "main" {
		t.Fatalf("verify divergence = %+v, want same shortest witness", report.Divergence)
	}

	constrained := indexsplit.MustOrder(3, indexsplit.Edge{From: 1, To: 2})
	second := indexsplit.FindShortestDivergence(reference, constrained)
	if second == nil || !reflect.DeepEqual(second.Prefix, []int{1, 2}) {
		t.Fatalf("constrained candidate divergence = %+v, want prefix [1 2]", second)
	}
	if second.Kind != indexsplit.DivergenceOutcome || second.Table.Name != "main" {
		t.Fatalf("second divergence kind/table = %v/%q", second.Kind, second.Table.Name)
	}
}

func TestSameTransactionKeySwapCommitsAtDeferredConstraint(t *testing.T) {
	cfg := indexsplit.IndexConfig{KeyColumns: []string{"k"}, NullPolicy: indexsplit.NullsNotDistinct}
	batch := &indexsplit.Batch{
		Name:  "same-tx-swap",
		Index: cfg,
		Transactions: []indexsplit.Transaction{{
			ID: "swap-keys",
			Updates: []indexsplit.Update{
				indexsplit.NewRowUpdate("A", map[string]indexsplit.Value{"k": indexsplit.IntValue(2)}),
				indexsplit.NewRowUpdate("B", map[string]indexsplit.Value{"k": indexsplit.IntValue(1)}),
			},
		}},
	}
	table := indexsplit.Table{
		"A": {"k": indexsplit.IntValue(1)},
		"B": {"k": indexsplit.IntValue(2)},
	}
	reference := mustReference(t, batch, indexsplit.CandidateTable{Name: "swap", Rows: table})
	run := reference.Runs[0]
	if run.Steps[0].Outcome != indexsplit.OutcomeCommitted {
		t.Fatalf("swap transaction outcome = %v, want committed; conflict=%+v", run.Steps[0].Outcome, run.Steps[0].Conflict)
	}
	entries := entryByRow(run.FinalIndex)
	if entries["A"].Key[0].Int != 2 || entries["B"].Key[0].Int != 1 {
		t.Fatalf("final swapped keys = A:%v B:%v", entries["A"].Key[0], entries["B"].Key[0])
	}

	midway := indexsplit.CloneTable(table)
	midway["A"]["k"] = indexsplit.IntValue(2)
	midwayIndex := indexsplit.BuildIndex(midway, cfg)
	if conflict := indexsplit.CheckUnique(midwayIndex, cfg); conflict == nil {
		t.Fatal("immediate first update duplicates key 2; deferred check must wait for transaction end")
	}

	bad, total, err := indexsplit.ExhaustiveCheck(reference)
	if err != nil || total != 1 || len(bad) != 0 {
		t.Fatalf("exhaustive swap check bad=%d total=%d err=%v", len(bad), total, err)
	}
}

func TestUnknownPredicateResultDoesNotEnterPartialIndex(t *testing.T) {
	cfg := indexsplit.IndexConfig{
		Name:       "partial_with_unknown",
		KeyColumns: []string{"k"},
		Predicate:  indexsplit.Eq(indexsplit.Col("f"), indexsplit.IntValue(1)),
		NullPolicy: indexsplit.NullsNotDistinct,
	}
	table := indexsplit.Table{
		"R1": {"k": indexsplit.IntValue(1), "f": indexsplit.IntValue(1)},
		"R2": {"k": indexsplit.IntValue(1), "f": indexsplit.NullValue()},
		"R3": {"k": indexsplit.IntValue(1), "f": indexsplit.IntValue(0)},
	}
	if snapshot := indexsplit.BuildIndex(table, cfg); len(snapshot.Entries) != 1 || snapshot.Entries[0].RowID != "R1" {
		t.Fatalf("BuildIndex = %#v, want only R1", snapshot.Entries)
	}

	batch := &indexsplit.Batch{
		Name:  "unknown-predicate",
		Index: cfg,
		Transactions: []indexsplit.Transaction{{
			ID: "touch-R1",
			Updates: []indexsplit.Update{
				indexsplit.NewRowUpdate("R1", map[string]indexsplit.Value{"note": indexsplit.StringValue("ok")}),
			},
		}},
	}
	reference := mustReference(t, batch, indexsplit.CandidateTable{Name: "three-vals", Rows: table})
	if reference.Runs[0].Steps[0].Outcome != indexsplit.OutcomeCommitted {
		t.Fatalf("transaction outcome = %v", reference.Runs[0].Steps[0].Outcome)
	}
	entries := reference.Runs[0].FinalIndex.Entries
	if len(entries) != 1 || entries[0].RowID != "R1" {
		t.Fatalf("final index entries = %#v, want only R1", entries)
	}
}

func TestSolverConsidersFourCandidateTables(t *testing.T) {
	batch := tripleBatch()
	main := tripleInitialTable()
	variant := indexsplit.CloneTable(main)
	variant["C"] = indexsplit.Row{"k": indexsplit.IntValue(1), "f": indexsplit.IntValue(1)}
	candidates := []indexsplit.CandidateTable{
		{Name: "main", Rows: main},
		{Name: "activated-C", Rows: variant},
		{Name: "copy-main", Rows: indexsplit.CloneTable(main)},
		{Name: "copy-variant", Rows: indexsplit.CloneTable(variant)},
	}
	reference, err := indexsplit.NewReference(batch, candidates)
	if err != nil {
		t.Fatalf("NewReference: %v", err)
	}
	solution, err := indexsplit.SolveMinimalOrder(reference)
	if err != nil {
		t.Fatalf("SolveMinimalOrder: %v", err)
	}
	report, err := indexsplit.VerifyOrder(reference, solution.Order)
	if err != nil {
		t.Fatalf("VerifyOrder: %v", err)
	}
	if !report.Valid {
		t.Fatalf("solution not valid for all four tables: %+v", report.Divergence)
	}
	plan, err := indexsplit.SolveTwoWorker(reference)
	if err != nil {
		t.Fatalf("SolveTwoWorker: %v", err)
	}
	planReport, err := indexsplit.VerifyOrder(reference, plan.Order)
	if err != nil {
		t.Fatalf("VerifyOrder plan: %v", err)
	}
	if !planReport.Valid {
		t.Fatalf("worker plan not valid for all four tables: %+v", planReport.Divergence)
	}
}

func TestFinalIndexDivergenceWhenOutcomesMatch(t *testing.T) {
	cfg := indexsplit.IndexConfig{KeyColumns: []string{"k"}}
	batch := &indexsplit.Batch{
		Name:  "overwrite-order",
		Index: cfg,
		Transactions: []indexsplit.Transaction{
			{ID: "set-key-2", Updates: []indexsplit.Update{
				indexsplit.NewRowUpdate("R", map[string]indexsplit.Value{"k": indexsplit.IntValue(2)}),
			}},
			{ID: "set-key-3", Updates: []indexsplit.Update{
				indexsplit.NewRowUpdate("R", map[string]indexsplit.Value{"k": indexsplit.IntValue(3)}),
			}},
		},
	}
	table := indexsplit.Table{"R": {"k": indexsplit.IntValue(1)}}
	reference := mustReference(t, batch, indexsplit.CandidateTable{Name: "overwrite", Rows: table})
	if got := reference.Runs[0].FinalIndex.Entries[0].Key[0].Int; got != 3 {
		t.Fatalf("reference final key = %d, want 3", got)
	}
	badOrders, total, err := indexsplit.ExhaustiveCheck(reference)
	if err != nil || total != 2 || len(badOrders) != 1 {
		t.Fatalf("exhaustive bad=%d total=%d err=%v", len(badOrders), total, err)
	}
	if !reflect.DeepEqual(badOrders[0].Order, []int{1, 0}) {
		t.Fatalf("bad order = %v, want [1 0]", badOrders[0].Order)
	}

	divergence := indexsplit.FindShortestDivergence(reference, indexsplit.Order{})
	if divergence == nil || divergence.Kind != indexsplit.DivergenceFinalIndex {
		t.Fatalf("divergence = %+v, want final-index kind", divergence)
	}
	if !reflect.DeepEqual(divergence.Prefix, []int{1, 0}) {
		t.Fatalf("prefix = %v, want [1 0]", divergence.Prefix)
	}
	if got := divergence.CandidatePrefixIndex.Entries[0].Key[0].Int; got != 2 {
		t.Fatalf("candidate witness key = %d, want 2", got)
	}
	if got := divergence.ReferencePrefixIndex.Entries[0].Key[0].Int; got != 3 {
		t.Fatalf("reference prefix key = %d, want 3", got)
	}
	if len(divergence.FinalIndexDiff.Added) != 1 || len(divergence.FinalIndexDiff.Removed) != 1 {
		t.Fatalf("final index diff = added %#v removed %#v", divergence.FinalIndexDiff.Added, divergence.FinalIndexDiff.Removed)
	}

	solution, err := indexsplit.SolveMinimalOrder(reference)
	if err != nil {
		t.Fatal(err)
	}
	if solution.EdgeCount != 1 || !reflect.DeepEqual(solution.Order.Edges, []indexsplit.Edge{{From: 0, To: 1}}) {
		t.Fatalf("solution = %+v, want one edge 0->1", solution)
	}
	report, err := indexsplit.VerifyOrder(reference, solution.Order)
	if err != nil || !report.Valid || report.ExtensionsChecked != 1 {
		t.Fatalf("solution verification report=%+v err=%v", report, err)
	}
}

func TestNullKeyPolicies(t *testing.T) {
	makeBatch := func(policy indexsplit.NullPolicy) *indexsplit.Batch {
		return &indexsplit.Batch{
			Name: "null-key-policy",
			Index: indexsplit.IndexConfig{
				KeyColumns: []string{"k"},
				NullPolicy: policy,
			},
			Transactions: []indexsplit.Transaction{{
				ID: "set-both-null",
				Updates: []indexsplit.Update{
					indexsplit.NewRowUpdate("R1", map[string]indexsplit.Value{"k": indexsplit.NullValue()}),
					indexsplit.NewRowUpdate("R2", map[string]indexsplit.Value{"k": indexsplit.NullValue()}),
				},
			}},
		}
	}
	initial := indexsplit.Table{
		"R1": {"k": indexsplit.IntValue(1)},
		"R2": {"k": indexsplit.IntValue(2)},
	}

	distinctReference := mustReference(t, makeBatch(indexsplit.NullsDistinct),
		indexsplit.CandidateTable{Name: "distinct", Rows: indexsplit.CloneTable(initial)})
	distinctStep := distinctReference.Runs[0].Steps[0]
	if distinctStep.Outcome != indexsplit.OutcomeCommitted {
		t.Fatalf("NULLS DISTINCT outcome = %v, want committed: %+v", distinctStep.Outcome, distinctStep.Conflict)
	}
	if len(distinctReference.Runs[0].FinalIndex.Entries) != 2 {
		t.Fatalf("NULLS DISTINCT index entries = %#v, want two NULL entries", distinctReference.Runs[0].FinalIndex.Entries)
	}
	for _, entry := range distinctReference.Runs[0].FinalIndex.Entries {
		if !entry.Key[0].IsNull() {
			t.Fatalf("entry %s key = %v, want NULL", entry.RowID, entry.Key[0])
		}
	}

	notDistinctReference := mustReference(t, makeBatch(indexsplit.NullsNotDistinct),
		indexsplit.CandidateTable{Name: "not-distinct", Rows: indexsplit.CloneTable(initial)})
	notDistinctStep := notDistinctReference.Runs[0].Steps[0]
	if notDistinctStep.Outcome != indexsplit.OutcomeConflict || notDistinctStep.Conflict == nil {
		t.Fatalf("NULLS NOT DISTINCT outcome = %v conflict=%+v, want conflict", notDistinctStep.Outcome, notDistinctStep.Conflict)
	}
	if !notDistinctStep.Conflict.Key[0].IsNull() || !reflect.DeepEqual(notDistinctStep.Conflict.RowIDs, []string{"R1", "R2"}) {
		t.Fatalf("NULL conflict = %+v", notDistinctStep.Conflict)
	}
	entries := entryByRow(notDistinctReference.Runs[0].FinalIndex)
	if entries["R1"].Key[0].Int != 1 || entries["R2"].Key[0].Int != 2 {
		t.Fatalf("failed NULL transaction should roll back keys: R1=%v R2=%v", entries["R1"].Key[0], entries["R2"].Key[0])
	}
}
