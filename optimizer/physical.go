package optimizer

import (
	"fmt"
	"strings"
)

// OpType identifies a physical operator.
type OpType int

const (
	OpScan OpType = iota
	OpHashJoin
	OpSortMergeJoin
	OpNestedLoopJoin
	OpSort
)

func (o OpType) String() string {
	switch o {
	case OpScan:
		return "Scan"
	case OpHashJoin:
		return "HashJoin"
	case OpSortMergeJoin:
		return "SortMergeJoin"
	case OpNestedLoopJoin:
		return "NestedLoopJoin"
	case OpSort:
		return "Sort"
	}
	return "?"
}

// Node is one node of a physical plan tree.
type Node struct {
	Op   OpType
	Card float64
	Cost float64

	Table  int
	JoinID int
	Keys   []ColumnRef
	// BuildLeft reports whether a hash join builds its hash table on the
	// left child (otherwise on the right child).
	BuildLeft bool
	Left      *Node
	Right     *Node
}

// plan is an internal candidate: a physical plan for one table subset
// together with the sort order its output provides.
type plan struct {
	root  *Node
	order []ColumnRef
	sorts int
	ops   int
}

// provides reports whether an output ordered by "have" also satisfies the
// required ordering "want" (prefix semantics).
func provides(have, want []ColumnRef) bool {
	if len(want) > len(have) {
		return false
	}
	for i := range want {
		if have[i] != want[i] {
			return false
		}
	}
	return true
}

// better implements the tie-breaking order between two plans for the same
// logical subset providing the same order at the same cost:
// fewer Sort operators, then fewer total operators, then the
// lexicographically smaller plan fingerprint.
func (p *plan) better(q *plan) bool {
	if p.sorts != q.sorts {
		return p.sorts < q.sorts
	}
	if p.ops != q.ops {
		return p.ops < q.ops
	}
	return planFingerprint(p.root) < planFingerprint(q.root)
}

// insertPlan inserts p into the Pareto frontier of one table subset.
//
// A plan q dominates p iff cost(q) <= cost(p) and the order provided by q
// has the order provided by p as a prefix (q can serve every consumer p
// can, at no higher cost). Dominated plans are discarded.
func insertPlan(frontier []*plan, p *plan) []*plan {
	cost := p.root.Cost
	for _, q := range frontier {
		qc := q.root.Cost
		if qc < cost && provides(q.order, p.order) {
			return frontier
		}
		if qc == cost && provides(q.order, p.order) {
			if provides(p.order, q.order) {
				if !p.better(q) {
					return frontier
				}
			} else {
				return frontier
			}
		}
	}
	out := frontier[:0]
	for _, q := range frontier {
		if cost <= q.root.Cost && provides(p.order, q.order) {
			continue
		}
		out = append(out, q)
	}
	return append(out, p)
}

// planFingerprint renders a deterministic canonical string of a plan tree,
// used as the final tie-breaker and in tests.
func planFingerprint(n *Node) string {
	var sb strings.Builder
	writeFingerprint(&sb, n)
	return sb.String()
}

func writeFingerprint(sb *strings.Builder, n *Node) {
	switch n.Op {
	case OpScan:
		fmt.Fprintf(sb, "(scan t%d)", n.Table)
	case OpSort:
		sb.WriteString("(sort")
		for _, k := range n.Keys {
			fmt.Fprintf(sb, " %v", k)
		}
		sb.WriteString(" ")
		writeFingerprint(sb, n.Left)
		sb.WriteString(")")
	default:
		fmt.Fprintf(sb, "(%s j%d", n.Op, n.JoinID)
		if n.Op == OpHashJoin {
			if n.BuildLeft {
				sb.WriteString(" build=L")
			} else {
				sb.WriteString(" build=R")
			}
		}
		sb.WriteString(" ")
		writeFingerprint(sb, n.Left)
		sb.WriteString(" ")
		writeFingerprint(sb, n.Right)
		sb.WriteString(")")
	}
}

// Plan is the optimizer output: a complete physical plan with its total
// estimated cost (including a top-level Sort when required).
type Plan struct {
	Root      *Node
	TotalCost float64
	Rows      float64
}

// String renders the plan as an indented operator tree.
func (p *Plan) String() string {
	var sb strings.Builder
	writePlan(&sb, p.Root, 0)
	fmt.Fprintf(&sb, "cost=%.1f rows=%.1f\n", p.TotalCost, p.Rows)
	return sb.String()
}

func writePlan(sb *strings.Builder, n *Node, depth int) {
	indent := strings.Repeat("  ", depth)
	switch n.Op {
	case OpScan:
		fmt.Fprintf(sb, "%sScan t%d (card=%.1f cost=%.1f)\n", indent, n.Table, n.Card, n.Cost)
	case OpSort:
		fmt.Fprintf(sb, "%sSort %v (card=%.1f cost=%.1f)\n", indent, n.Keys, n.Card, n.Cost)
		writePlan(sb, n.Left, depth+1)
	default:
		extra := ""
		if n.Op == OpHashJoin {
			if n.BuildLeft {
				extra = " build=left"
			} else {
				extra = " build=right"
			}
		}
		fmt.Fprintf(sb, "%s%s j%d%s (card=%.1f cost=%.1f)\n", indent, n.Op, n.JoinID, extra, n.Card, n.Cost)
		writePlan(sb, n.Left, depth+1)
		writePlan(sb, n.Right, depth+1)
	}
}
