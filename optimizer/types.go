// Package optimizer implements a cost-based join-ordering and physical
// plan optimizer for relational queries over at most MaxTables base tables.
//
// The optimizer enumerates the bushy join space with DPccp (connected
// subgraph / complement pair enumeration) over the query hypergraph, and
// jointly performs physical operator selection (hash join, sort-merge join,
// nested-loop join) and interesting-order tracking: for every logical table
// subset it keeps a Pareto frontier of plans distinguished by the physical
// sort order they provide, so that a slightly more expensive plan whose
// output order is useful upstream (merge-join keys or the final ORDER BY)
// is never pruned prematurely.
//
// Outer joins are handled with the classical SES/TES machinery
// (syntactic / total eligibility sets). The rules implemented here are
// deliberately conservative: a left outer join may only be evaluated with
// exactly its syntactic left (preserved) and right (null-supplying) inputs,
// which forbids every reordering that is not provably semantics-preserving.
// See README.md for the precise cost formulas and tie-breaking rules.
package optimizer

import "fmt"

// MaxTables is the maximum number of base tables in a query.
const MaxTables = 12

// PredOp is a comparison operator used in filters and join predicates.
type PredOp int

const (
	PredEq PredOp = iota // =
	PredLt               // <
	PredLE               // <=
	PredGt               // >
	PredGE               // >=
)

// ColumnRef identifies a column of a base table by table and column index.
type ColumnRef struct {
	Table  int
	Column int
}

func (c ColumnRef) String() string { return fmt.Sprintf("t%d.c%d", c.Table, c.Column) }

// Column describes one column of a base table.
type Column struct {
	Name string
	// NDV is the number of distinct values (before single-table filters).
	NDV float64
}

// Filter is a single-table predicate of the form "column <op> constant".
type Filter struct {
	Column ColumnRef
	Op     PredOp
	// Value is the comparison constant. The optimizer itself only needs
	// selectivities; Value is used by the reference evaluator in tests.
	Value int64
	// Selectivity, when > 0, overrides the selectivity that would be
	// derived from the column NDV (1/NDV for equality, 1/3 otherwise).
	Selectivity float64
}

// Table describes one base relation.
type Table struct {
	Name    string
	Rows    float64 // cardinality before filters
	Columns []Column
}

// JoinType distinguishes inner joins from left outer joins.
type JoinType int

const (
	// Inner is a fully commutative and associative inner join.
	Inner JoinType = iota
	// LeftOuter preserves every row of its left (preserved) input and
	// null-pads the columns of its right (null-supplying) input.
	LeftOuter
)

// JoinPred is one predicate conjunct between two columns. PredEq makes it
// an equi-join predicate (usable by hash and sort-merge joins); any other
// operator makes it a theta predicate (nested-loop only).
type JoinPred struct {
	Left, Right ColumnRef
	Op          PredOp
}

// JoinEdge is one join operator of the canonical operator tree.
//
// The canonical tree is defined by the order of Joins in Query.Joins:
// each JoinEdge merges the (already formed) components covering exactly
// Left and Right into one component, i.e. the joins describe a binary
// operator tree bottom-up. For Inner edges the Left/Right designation is
// purely syntactic; for LeftOuter edges Left is the preserved side and
// Right the null-supplying side.
type JoinEdge struct {
	Type  JoinType
	Left  []int // base table indexes of the left operand
	Right []int // base table indexes of the right operand
	Preds []JoinPred
}

// Query is the optimizer input.
type Query struct {
	Tables []Table
	// Filters[i] holds the single-table predicates of Tables[i].
	Filters [][]Filter
	// Joins lists the join operators bottom-up; len(Joins) must equal
	// len(Tables)-1 and the canonical tree must cover all tables.
	Joins []JoinEdge
	// OrderBy is the required final ordering (may be empty).
	OrderBy []ColumnRef
	// MemTuples is the hash-build memory budget in tuples. A hash join
	// whose build side exceeds it pays a spill penalty. <= 0 means
	// unbounded memory.
	MemTuples float64
}

func (q *Query) validate() error {
	n := len(q.Tables)
	if n == 0 {
		return fmt.Errorf("optimizer: query has no tables")
	}
	if n > MaxTables {
		return fmt.Errorf("optimizer: %d tables exceed the maximum of %d", n, MaxTables)
	}
	if len(q.Filters) != 0 && len(q.Filters) != n {
		return fmt.Errorf("optimizer: Filters must be empty or match the table count")
	}
	if len(q.Joins) != n-1 {
		return fmt.Errorf("optimizer: need exactly %d joins for %d tables, got %d", n-1, n, len(q.Joins))
	}
	checkRef := func(c ColumnRef) error {
		if c.Table < 0 || c.Table >= n || c.Column < 0 || c.Column >= len(q.Tables[c.Table].Columns) {
			return fmt.Errorf("optimizer: invalid column reference %v", c)
		}
		return nil
	}
	for _, fs := range q.Filters {
		for _, f := range fs {
			if err := checkRef(f.Column); err != nil {
				return err
			}
		}
	}
	for _, c := range q.OrderBy {
		if err := checkRef(c); err != nil {
			return err
		}
	}
	for i := range q.Joins {
		j := &q.Joins[i]
		if len(j.Left) == 0 || len(j.Right) == 0 {
			return fmt.Errorf("optimizer: join %d has an empty operand", i)
		}
		if len(j.Preds) == 0 {
			return fmt.Errorf("optimizer: join %d has no predicate (cross products are not supported)", i)
		}
		for _, p := range j.Preds {
			if err := checkRef(p.Left); err != nil {
				return err
			}
			if err := checkRef(p.Right); err != nil {
				return err
			}
			if p.Left.Table == p.Right.Table {
				return fmt.Errorf("optimizer: join %d predicate references one table twice", i)
			}
		}
	}
	return nil
}
