package changebuffer

import "sort"

// CoalesceOps performs the Change Buffer's merge-cancellation fold. It takes
// a SeqNo-ordered batch for one page and returns a minimal ordered stream with
// the SAME logical effect when applied to any starting page state (absent,
// alive or delete-marked). The canonical Engine merge still applies the full
// original stream to preserve strict commit timing and identical split/space
// evolution; this fold is the cancellation index used for compaction metrics
// and is covered by an equivalence property test.
//
// For each record identity the chain is reduced by scanning from the end:
//
//   - A chain containing only Delete-Mark ops collapses to one Mark (Mark is
//     idempotent and a no-op on absent records).
//   - If the last Insert/Purge is a Purge, every later op is a Mark that is a
//     no-op on the removed record, so the whole chain collapses to that Purge.
//   - If the last Insert is followed only by Marks, the Insert (with its final
//     payload) must be retained because it creates/resurrects the record even
//     when the page previously lacked it; the trailing Marks collapse to one.
//     Earlier ops for the same RID are redundant because the last Insert or
//     Purge overwrites all prior state.
//
// Examples:
//
//	Insert(a) -> DeleteMark(a) -> DeletePurge(a) => DeletePurge(a)
//	Insert(a,p1) -> Insert(a,p2)                 => Insert(a,p2)
//	Insert(a) -> DeleteMark(a)                    => Insert(a) -> DeleteMark(a)
//	DeleteMark(a) -> DeleteMark(a)                => DeleteMark(a)
func CoalesceOps(ops []*Op) []*Op {
	byRID := make(map[RID][]*Op)
	order := make([]RID, 0)
	for _, op := range ops {
		if _, ok := byRID[op.RID]; !ok {
			order = append(order, op.RID)
		}
		byRID[op.RID] = append(byRID[op.RID], op)
	}

	reduced := make([]*Op, 0, len(ops))
	for _, rid := range order {
		chain := byRID[rid]
		// Last Insert or Purge in the chain determines the overwrite point.
		lastOverwrite := -1
		for i := len(chain) - 1; i >= 0; i-- {
			if chain[i].Type == OpInsert || chain[i].Type == OpDeletePurge {
				lastOverwrite = i
				break
			}
		}
		if lastOverwrite == -1 {
			// Chain of Marks only: one Mark suffices.
			reduced = append(reduced, cloneOp(chain[len(chain)-1]))
			continue
		}
		overwrite := chain[lastOverwrite]
		if overwrite.Type == OpDeletePurge {
			// Trailing Marks after a purge are no-ops; collapse to the Purge.
			reduced = append(reduced, cloneOp(overwrite))
			continue
		}
		// Last overwrite is an Insert: retain it (final payload), then collapse
		// all trailing Marks into the last Mark of the chain.
		reduced = append(reduced, cloneOp(overwrite))
		lastMark := -1
		for i := lastOverwrite + 1; i < len(chain); i++ {
			if chain[i].Type == OpDeleteMark {
				lastMark = i
			}
		}
		if lastMark >= 0 {
			reduced = append(reduced, cloneOp(chain[lastMark]))
		}
	}
	sort.Slice(reduced, func(i, j int) bool { return reduced[i].Key.Less(reduced[j].Key) })
	return reduced
}

func cloneOp(op *Op) *Op {
	if op == nil {
		return nil
	}
	cp := *op
	cp.Payload = cloneBytes(op.Payload)
	return &cp
}

// CancellationCount reports how many raw ops are folded away by CoalesceOps.
func CancellationCount(ops []*Op) int {
	return len(ops) - len(CoalesceOps(ops))
}
