package quorum

import (
	"fmt"
	"sort"
	"strings"
)

// LinOp is one recorded operation on a single register (logical block).
// InvokeSeq/CompleteSeq are monotonic event-history sequence numbers used
// for real-time precedence.
type LinOp struct {
	ID          uint64
	Write       bool
	Value       string
	InvokeSeq   uint64
	CompleteSeq uint64
}

// RegisterHistory is the sequential specification input for one block.
type RegisterHistory struct {
	Block   BlockID
	Initial string
	Ops     []LinOp
}

// LinearizationError describes a history with no valid linearization.
type LinearizationError struct {
	Block  BlockID
	Reason string
	OpIDs  []uint64
}

func (e *LinearizationError) Error() string {
	return fmt.Sprintf("quorum: history for block %q is not linearizable: %s", e.Block, e.Reason)
}

// CheckRegister verifies that a read/write register history is
// linearizable under the atomic-register specification. It returns a valid
// linearization as the ordered operation IDs on success.
//
// The search is the Wing-Gong DFS with two pruning rules:
//   - an operation can only be placed after every operation that completed
//     before it was invoked (real-time order),
//   - a read can only be placed when the current register value equals the
//     value it returned.
//
// A failed (remaining-mask, current-value) state is memoized.
func CheckRegister(h RegisterHistory) ([]uint64, error) {
	n := len(h.Ops)
	if n == 0 {
		return nil, nil
	}
	if n > 63 {
		return nil, &LinearizationError{
			Block: h.Block, Reason: fmt.Sprintf("checker supports at most 63 ops per block, got %d", n),
		}
	}
	full := uint64(1)<<uint(n) - 1
	failed := make(map[string]bool)

	var dfs func(mask uint64, current string, path []uint64) []uint64
	dfs = func(mask uint64, current string, path []uint64) []uint64 {
		if mask == full {
			return path
		}
		key := fmt.Sprintf("%016x|%s", mask, current)
		if failed[key] {
			return nil
		}
		for i := 0; i < n; i++ {
			bit := uint64(1) << uint(i)
			if mask&bit != 0 {
				continue
			}
			op := h.Ops[i]
			happensBefore := false
			for j := 0; j < n; j++ {
				jbit := uint64(1) << uint(j)
				if mask&jbit == 0 && h.Ops[j].CompleteSeq < op.InvokeSeq {
					happensBefore = true
					break
				}
			}
			if happensBefore {
				continue
			}
			nextPath := make([]uint64, 0, len(path)+1)
			nextPath = append(nextPath, path...)
			nextPath = append(nextPath, op.ID)
			if op.Write {
				if witness := dfs(mask|bit, op.Value, nextPath); witness != nil {
					return witness
				}
			} else if op.Value == current {
				if witness := dfs(mask|bit, current, nextPath); witness != nil {
					return witness
				}
			}
		}
		failed[key] = true
		return nil
	}

	witness := dfs(0, h.Initial, make([]uint64, 0, n))
	if witness == nil {
		ids := make([]uint64, 0, n)
		for _, op := range h.Ops {
			ids = append(ids, op.ID)
		}
		return nil, &LinearizationError{
			Block:  h.Block,
			Reason: "no permutation respects real-time order and read-from-write",
			OpIDs:  ids,
		}
	}
	return witness, nil
}

// ClusterHistory builds a RegisterHistory from the successful client ops of
// one block. Failed operations (e.g. fenced stale masters) are excluded;
// their rejection is asserted separately by scenario tests.
func ClusterHistory(c *Cluster, block BlockID) RegisterHistory {
	h := RegisterHistory{Block: block, Initial: ""}
	ids := make([]uint64, 0, len(c.ops))
	for id := range c.ops {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	for _, id := range ids {
		op := c.ops[id]
		if op.Block != block || !op.Ok {
			continue
		}
		h.Ops = append(h.Ops, LinOp{
			ID:          op.ID,
			Write:       op.Kind == "write",
			Value:       string(op.Value),
			InvokeSeq:   op.InvokeSeq,
			CompleteSeq: op.CompleteSeq,
		})
	}
	return h
}

// FormatWitness renders a linearization order as op ids with kinds.
func FormatWitness(h RegisterHistory, witness []uint64) string {
	byID := make(map[uint64]LinOp, len(h.Ops))
	for _, op := range h.Ops {
		byID[op.ID] = op
	}
	parts := make([]string, 0, len(witness))
	for _, id := range witness {
		op := byID[id]
		kind := "R"
		if op.Write {
			kind = "W"
		}
		parts = append(parts, fmt.Sprintf("%s%d(%q)", kind, id, op.Value))
	}
	return strings.Join(parts, " -> ")
}
