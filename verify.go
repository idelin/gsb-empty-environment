package indexsplit

import (
	"fmt"
)

// DivergenceKind identifies the first observable violation in a witness prefix.
type DivergenceKind uint8

const (
	// DivergenceOutcome means a transaction's conflict/commit result differs.
	DivergenceOutcome DivergenceKind = iota
	// DivergenceFinalIndex means all outcomes matched but the final index differs.
	DivergenceFinalIndex
)

func (k DivergenceKind) String() string {
	if k == DivergenceOutcome {
		return "transaction-outcome"
	}
	return "final-index"
}

// Divergence is a shortest counterexample for an incorrect candidate order.
type Divergence struct {
	Order                 Order
	Kind                  DivergenceKind
	Prefix                []int
	PrefixLength          int
	Step                  int
	TxIndex               int
	Table                 CandidateTable
	Expected              StepRecord
	Actual                StepRecord
	ReferencePrefixIndex  IndexSnapshot
	CandidatePrefixIndex  IndexSnapshot
	PrefixIndexDiff       IndexDiff
	ReferenceFinalIndex   IndexSnapshot
	CandidateWitnessIndex IndexSnapshot
	FinalIndexDiff        IndexDiff
	ReferenceTrace        []StepRecord
	CandidateTrace        []StepRecord
	Message               string
}

// VerificationReport summarizes exhaustive candidate-order verification.
type VerificationReport struct {
	Valid             bool
	ExtensionsChecked int
	Divergence        *Divergence
}

type orderGoodCache struct {
	good map[string]bool
}

func newOrderGoodCache() *orderGoodCache {
	return &orderGoodCache{good: make(map[string]bool)}
}

func (c *orderGoodCache) isGood(reference *ReferenceSet, order []int) bool {
	key := orderKey(order)
	if good, ok := c.good[key]; ok {
		return good
	}
	good := reference.OrderEquivalentFast(order)
	c.good[key] = good
	return good
}

func findBadExtension(reference *ReferenceSet, order Order, cache *orderGoodCache) (badOrder []int, hasBad bool, checked int) {
	if cache == nil {
		cache = newOrderGoodCache()
	}
	n := len(reference.Batch.Transactions)
	ForEachExtension(n, order.Edges, func(candidate []int) bool {
		checked++
		good := cache.isGood(reference, candidate)
		if !good {
			badOrder = append([]int(nil), candidate...)
			return true
		}
		return false
	})
	return badOrder, badOrder != nil, checked
}

// VerifyOrder exhaustively checks every topological extension of candidate.
func VerifyOrder(reference *ReferenceSet, candidate Order) (*VerificationReport, error) {
	n := len(reference.Batch.Transactions)
	normalized, err := NormalizeOrder(n, candidate.Edges)
	if err != nil {
		return nil, err
	}
	cache := newOrderGoodCache()
	report := &VerificationReport{}
	var bad []int
	ForEachExtension(n, normalized.Edges, func(order []int) bool {
		report.ExtensionsChecked++
		good := cache.isGood(reference, order)
		if !good {
			bad = append([]int(nil), order...)
			return true
		}
		return false
	})
	if bad == nil {
		report.Valid = true
		return report, nil
	}
	divergence := FindShortestDivergence(reference, normalized)
	if divergence == nil {
		return nil, fmt.Errorf("internal error: bad extension %v found but no shortest divergence", bad)
	}
	report.Divergence = divergence
	return report, nil
}

// Diagnose is a convenience wrapper returning the shortest divergence for an
// incorrect candidate order, or nil when the candidate is valid.
func Diagnose(reference *ReferenceSet, candidate Order) (*Divergence, error) {
	report, err := VerifyOrder(reference, candidate)
	if err != nil {
		return nil, err
	}
	if report.Valid {
		return nil, nil
	}
	return report.Divergence, nil
}

type liveState struct {
	table Table
	index IndexSnapshot
}

func rootLiveStates(reference *ReferenceSet) []liveState {
	states := make([]liveState, len(reference.Candidates))
	for i, candidate := range reference.Candidates {
		table := CloneTable(candidate.Rows)
		states[i] = liveState{table: table, index: BuildIndex(table, reference.Batch.Index)}
	}
	return states
}

func advanceLive(state liveState, txIndex int, batch *Batch) (liveState, StepRecord) {
	beforeIndex := state.index
	tentativeTable := CloneTable(state.table)
	record, attemptedIndex := executeTransaction(txIndex, batch.Transactions[txIndex], tentativeTable, batch.Index)
	record.Attempted = DiffIndex(beforeIndex, attemptedIndex)
	if record.Outcome == OutcomeCommitted {
		record.Committed = record.Attempted
		return liveState{table: tentativeTable, index: attemptedIndex}, record
	}
	record.Committed = IndexDiff{}
	return state, record
}

func buildDivergence(reference *ReferenceSet, candidate Order, prefix []int, tableIndex int, kind DivergenceKind, step int, actual StepRecord) *Divergence {
	candidateRun, err := ExecutePrefix(reference.Batch, reference.Candidates[tableIndex].Rows, prefix)
	if err != nil {
		panic(err)
	}
	referenceRun := reference.Runs[tableIndex]
	length := len(prefix)
	expected := referenceRun.ByTx[prefix[step]]
	if kind == DivergenceFinalIndex && len(candidateRun.Steps) > 0 {
		actual = candidateRun.Steps[len(candidateRun.Steps)-1]
	}

	divergence := &Divergence{
		Order:                 candidate,
		Kind:                  kind,
		Prefix:                append([]int(nil), prefix...),
		PrefixLength:          length,
		Step:                  step,
		TxIndex:               prefix[step],
		Table:                 reference.Candidates[tableIndex],
		Expected:              expected,
		Actual:                actual,
		ReferencePrefixIndex:  cloneSnapshot(referenceRun.Cuts[length]),
		CandidatePrefixIndex:  cloneSnapshot(candidateRun.Cuts[length]),
		PrefixIndexDiff:       DiffIndex(referenceRun.Cuts[length], candidateRun.Cuts[length]),
		ReferenceFinalIndex:   cloneSnapshot(referenceRun.FinalIndex),
		CandidateWitnessIndex: cloneSnapshot(candidateRun.FinalIndex),
		FinalIndexDiff:        DiffIndex(referenceRun.FinalIndex, candidateRun.FinalIndex),
		ReferenceTrace:        append([]StepRecord(nil), referenceRun.Steps...),
		CandidateTrace:        append([]StepRecord(nil), candidateRun.Steps...),
	}
	if kind == DivergenceOutcome {
		divergence.Message = fmt.Sprintf(
			"prefix %v on initial table %q diverges at step %d (transaction %d): expected %s, got %s",
			prefix, divergence.Table.Name, step, divergence.TxIndex, expected.Outcome, actual.Outcome)
	} else {
		divergence.Message = fmt.Sprintf(
			"prefix %v on initial table %q has matching outcomes but final index differs",
			prefix, divergence.Table.Name)
	}
	return divergence
}

// FindShortestDivergence searches prefix lengths in increasing order and returns
// the first witness. Outcome mismatches are detected as soon as their
// transaction executes; final-index mismatches are detected at complete orders.
func FindShortestDivergence(reference *ReferenceSet, candidate Order) *Divergence {
	n := len(reference.Batch.Transactions)
	normalized, err := NormalizeOrder(n, candidate.Edges)
	if err != nil {
		return nil
	}
	pred := normalized.PredMasks(n)
	roots := rootLiveStates(reference)

	for limit := 1; limit <= n; limit++ {
		var found *Divergence
		var search func(path []int, done uint64, states []liveState)
		search = func(path []int, done uint64, states []liveState) {
			if found != nil || len(path) == limit {
				return
			}
			for next := 0; next < n; next++ {
				bit := uint64(1) << next
				if done&bit != 0 || pred[next]&^done != 0 {
					continue
				}
				childPath := append(append([]int(nil), path...), next)
				childStates := make([]liveState, len(states))
				mismatchTable := -1
				var actual StepRecord
				for tableIndex, state := range states {
					child, record := advanceLive(state, next, reference.Batch)
					childStates[tableIndex] = child
					expected := reference.Runs[tableIndex].ByTx[next]
					if !sameStepObservable(expected, record) {
						mismatchTable = tableIndex
						actual = record
						break
					}
				}
				if mismatchTable >= 0 {
					found = buildDivergence(reference, normalized, childPath, mismatchTable,
						DivergenceOutcome, len(childPath)-1, actual)
					return
				}
				if len(childPath) == n {
					for tableIndex, state := range childStates {
						if !state.index.Equal(reference.Runs[tableIndex].FinalIndex) {
							found = buildDivergence(reference, normalized, childPath, tableIndex,
								DivergenceFinalIndex, n-1, reference.Runs[tableIndex].ByTx[next])
							return
						}
					}
				}
				if len(childPath) < limit {
					search(childPath, done|bit, childStates)
				}
			}
		}
		search(nil, 0, roots)
		if found != nil {
			return found
		}
	}
	return nil
}
