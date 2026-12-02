package indexsplit

import (
	"fmt"
)

// ReferenceSet contains the original ordered reference runs for every
// candidate initial table.
type ReferenceSet struct {
	Batch      *Batch
	Candidates []CandidateTable
	Runs       []*Run
}

// NewReference executes the untouched original batch once per candidate
// initial table. Candidate tables are cloned by the executor.
func NewReference(batch *Batch, candidates []CandidateTable) (*ReferenceSet, error) {
	if batch == nil {
		return nil, fmt.Errorf("nil batch")
	}
	if len(candidates) == 0 {
		return nil, fmt.Errorf("at least one candidate initial table is required")
	}
	reference := &ReferenceSet{
		Batch:      batch,
		Candidates: append([]CandidateTable(nil), candidates...),
		Runs:       make([]*Run, 0, len(candidates)),
	}
	original := identityOrder(len(batch.Transactions))
	for i, candidate := range candidates {
		run, err := ExecuteOrder(batch, candidate.Rows, original)
		if err != nil {
			return nil, fmt.Errorf("candidate %d (%s): %w", i, candidate.Name, err)
		}
		run.Candidate = i
		reference.Runs = append(reference.Runs, run)
	}
	return reference, nil
}

// NewReferenceTables is a convenience wrapper around NewReference.
func NewReferenceTables(batch *Batch, tables []Table) (*ReferenceSet, error) {
	candidates := make([]CandidateTable, len(tables))
	for i, table := range tables {
		candidates[i] = CandidateTable{Name: fmt.Sprintf("initial-%d", i), Rows: table}
	}
	return NewReference(batch, candidates)
}

// EvaluateOrder runs one complete transaction order against every candidate
// initial table.
func (r *ReferenceSet) EvaluateOrder(order []int) ([]*Run, error) {
	runs := make([]*Run, 0, len(r.Candidates))
	for i, candidate := range r.Candidates {
		run, err := ExecuteOrder(r.Batch, candidate.Rows, order)
		if err != nil {
			return nil, err
		}
		run.Candidate = i
		runs = append(runs, run)
	}
	return runs, nil
}

// OrderEquivalent reports whether a complete order has the same per-transaction
// observable outcomes and final index as the original batch on every candidate.
func (r *ReferenceSet) OrderEquivalent(order []int) (bool, error) {
	runs, err := r.EvaluateOrder(order)
	if err != nil {
		return false, err
	}
	return RunsEquivalent(r.Runs, runs), nil
}

// OrderEquivalentFast checks only the solver-visible observables without
// building diagnostic diffs or cut snapshots.
func (r *ReferenceSet) OrderEquivalentFast(order []int) bool {
	for candidateIndex, candidate := range r.Candidates {
		currentTable := CloneTable(candidate.Rows)
		currentIndex := BuildIndex(currentTable, r.Batch.Index)
		for _, txIndex := range order {
			undo := newTransactionUndo()
			record, snapshot := executeTransactionWithUndo(
				txIndex, r.Batch.Transactions[txIndex], currentTable, r.Batch.Index, undo, false)
			expected := r.Runs[candidateIndex].ByTx[txIndex]
			if !sameStepObservable(expected, record) {
				return false
			}
			if record.Outcome == OutcomeCommitted {
				currentIndex = snapshot
			}
		}
		if !currentIndex.Equal(r.Runs[candidateIndex].FinalIndex) {
			return false
		}
	}
	return true
}

// RunsEquivalent compares reference and candidate runs candidate by candidate.
func RunsEquivalent(reference, candidate []*Run) bool {
	if len(reference) != len(candidate) {
		return false
	}
	for i := range reference {
		ref := reference[i]
		got := candidate[i]
		if len(ref.ByTx) != len(got.ByTx) {
			return false
		}
		for txIndex := range ref.ByTx {
			if !sameStepObservable(ref.ByTx[txIndex], got.ByTx[txIndex]) {
				return false
			}
		}
		if !ref.FinalIndex.Equal(got.FinalIndex) {
			return false
		}
	}
	return true
}
