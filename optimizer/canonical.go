package optimizer

import "fmt"

// joinOp is the internal, normalized form of a JoinEdge: one node of the
// canonical operator tree together with its SES/TES eligibility sets.
type joinOp struct {
	id   int
	typ  JoinType
	left uint64 // table bitmask of the canonical left operand
	rite uint64 // table bitmask of the canonical right operand
	ses  uint64 // syntactic eligibility set: tables referenced by Preds
	tes  uint64 // total eligibility set (see buildJoinOps)

	equi  []JoinPred // PredEq predicates
	theta []JoinPred // non-equi predicates
}

// maskOf converts a table index list to a bitmask.
func maskOf(tables []int) (uint64, error) {
	var m uint64
	for _, t := range tables {
		if t < 0 || t >= MaxTables {
			return 0, fmt.Errorf("optimizer: table index %d out of range", t)
		}
		if m&(uint64(1)<<t) != 0 {
			return 0, fmt.Errorf("optimizer: duplicate table index %d", t)
		}
		m |= uint64(1) << t
	}
	return m, nil
}

// buildJoinOps validates the canonical operator tree and computes SES/TES
// for every join operator.
//
// Canonical tree construction: the joins are processed in the order given;
// each join must merge exactly two existing components (initially the
// singletons) — its Left and Right table sets. After all joins, a single
// component covering all tables must remain.
//
// Eligibility sets:
//   - SES(j) = tables referenced by j's predicates.
//   - TES(j) = SES(j) for inner joins.
//   - TES(j) = SES(j) ∪ tables(left) ∪ tables(right) for left outer joins.
//
// Together with the combination rules in optimize.go this implements the
// conservative outer-join reordering restrictions: an inner join may be
// applied to any pair of subplans whose union covers its TES and splits its
// SES, while a left outer join may only be applied to exactly its canonical
// operands. The latter makes partial null-supplying-side subplans
// unreachable, which forbids every non-equivalent reordering (no
// commutation, no association across the outer-join boundary).
func buildJoinOps(q *Query) ([]*joinOp, error) {
	n := len(q.Tables)
	components := make(map[uint64]bool, 2*n)
	for i := 0; i < n; i++ {
		components[uint64(1)<<i] = true
	}
	ops := make([]*joinOp, 0, n-1)
	for i := range q.Joins {
		e := &q.Joins[i]
		lm, err := maskOf(e.Left)
		if err != nil {
			return nil, fmt.Errorf("join %d: %w", i, err)
		}
		rm, err := maskOf(e.Right)
		if err != nil {
			return nil, fmt.Errorf("join %d: %w", i, err)
		}
		if lm&rm != 0 {
			return nil, fmt.Errorf("join %d: left and right operands overlap", i)
		}
		if !components[lm] || !components[rm] {
			return nil, fmt.Errorf("join %d: operands do not match previously formed components (joins must be listed bottom-up)", i)
		}
		op := &joinOp{id: i, typ: e.Type, left: lm, rite: rm}
		for _, p := range e.Preds {
			lt, rt := uint64(1)<<p.Left.Table, uint64(1)<<p.Right.Table
			if (lt&lm == 0 && lt&rm == 0) || (rt&lm == 0 && rt&rm == 0) {
				return nil, fmt.Errorf("join %d: predicate %v=%v references tables outside its operands", i, p.Left, p.Right)
			}
			if (lt&lm != 0) == (rt&lm != 0) {
				return nil, fmt.Errorf("join %d: predicate %v=%v does not connect the two operands", i, p.Left, p.Right)
			}
			op.ses |= lt | rt
			if p.Op == PredEq {
				op.equi = append(op.equi, p)
			} else {
				op.theta = append(op.theta, p)
			}
		}
		op.tes = op.ses
		if e.Type == LeftOuter {
			op.tes |= lm | rm
		}
		delete(components, lm)
		delete(components, rm)
		components[lm|rm] = true
		ops = append(ops, op)
	}
	full := uint64(1)<<n - 1
	if !components[full] || len(components) != 1 {
		return nil, fmt.Errorf("optimizer: joins do not form a single connected tree over all tables")
	}
	return ops, nil
}
