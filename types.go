// Package cascades implements a small, dependency-free Cascades query
// optimizer.  It is intended to be embedded by SQL execution engines: the
// caller supplies logical expressions and table statistics, and receives a
// physical plan annotated with estimated cost and physical properties.
package cascades

import (
	"fmt"
	"math"
	"sort"
	"strings"
)

// ColumnRef identifies a column. Table may be empty for an unqualified
// reference; it is resolved against the table being scanned where possible.
type ColumnRef struct {
	Table  string
	Column string
}

// Col builds a column reference.
//
//	Col("orders", "id")
//	Col("id")
func Col(parts ...string) ColumnRef {
	switch len(parts) {
	case 0:
		return ColumnRef{}
	case 1:
		return ColumnRef{Column: parts[0]}
	default:
		return ColumnRef{Table: parts[0], Column: parts[1]}
	}
}

func (c ColumnRef) String() string {
	if c.Table == "" {
		return c.Column
	}
	if c.Column == "" {
		return c.Table
	}
	return c.Table + "." + c.Column
}

func normalizeColumn(c ColumnRef, table string) ColumnRef {
	if c.Table == "" {
		c.Table = table
	}
	return c
}

// ColumnStats is the catalog statistics for one column.
type ColumnStats struct {
	Distinct     float64
	Min          float64
	Max          float64
	NullFraction float64
}

// NewColumnStats returns column statistics with a distinct-value estimate.
func NewColumnStats(distinct float64) ColumnStats {
	return ColumnStats{Distinct: distinct}
}

// Index describes a secondary index. Columns in ascending order are the
// default; Descending may be shorter than Columns.
type Index struct {
	Name       string
	Columns    []ColumnRef
	Descending []bool
}

// IndexOn is a convenience constructor for an index whose column table names
// are supplied later by the scanned table.
func IndexOn(name string, columns ...string) Index {
	idx := Index{Name: name}
	for _, c := range columns {
		idx.Columns = append(idx.Columns, ColumnRef{Column: c})
	}
	return idx
}

// NewIndex is a convenience constructor using qualified column references.
func NewIndex(name string, columns ...ColumnRef) Index {
	return Index{Name: name, Columns: columns}
}

// TableStats is a table catalog entry. A zero Rows value means an empty table.
type TableStats struct {
	Name    string
	Rows    float64
	Columns map[string]ColumnStats
	Indexes []Index
}

// Table is an alias kept for callers that prefer the shorter catalog name.
type Table = TableStats

// NewTable creates a catalog table.
func NewTable(name string, rows float64, columns map[string]ColumnStats) *TableStats {
	return &TableStats{Name: name, Rows: rows, Columns: columns}
}

// AddColumn adds or replaces one column's statistics.
func (t *TableStats) AddColumn(name string, stats ColumnStats) {
	if t.Columns == nil {
		t.Columns = make(map[string]ColumnStats)
	}
	t.Columns[name] = stats
}

// Catalog is the statistics catalog used by the memo.
type Catalog struct {
	Tables map[string]*TableStats
}

// NewCatalog creates a catalog. Nil entries are ignored.
func NewCatalog(tables ...*TableStats) *Catalog {
	c := &Catalog{Tables: make(map[string]*TableStats)}
	for _, t := range tables {
		if t != nil {
			c.Tables[t.Name] = t
		}
	}
	return c
}

// AddTable adds or replaces a table.
func (c *Catalog) AddTable(t *TableStats) {
	if c == nil || t == nil {
		return
	}
	if c.Tables == nil {
		c.Tables = make(map[string]*TableStats)
	}
	c.Tables[t.Name] = t
}

// Add is shorthand for AddTable.
func (c *Catalog) Add(t *TableStats) { c.AddTable(t) }

// Table returns a table entry or nil.
func (c *Catalog) Table(name string) *TableStats {
	if c == nil {
		return nil
	}
	return c.Tables[name]
}

// Stats is an estimated relation cardinality and column statistics.
type Stats struct {
	Rows    float64
	Columns map[ColumnRef]ColumnStats
}

// Column returns the stats for ref. Unqualified references are matched when
// exactly one column with that name exists.
func (s Stats) Column(ref ColumnRef) (ColumnStats, bool) {
	if s.Columns == nil {
		return ColumnStats{}, false
	}
	if v, ok := s.Columns[ref]; ok {
		return v, true
	}
	if ref.Table != "" {
		if v, ok := s.Columns[ColumnRef{Column: ref.Column}]; ok {
			return v, true
		}
	}
	var found ColumnStats
	count := 0
	for c, v := range s.Columns {
		if c.Column == ref.Column && (ref.Table == "" || c.Table == ref.Table) {
			found = v
			count++
		}
	}
	if count == 1 {
		return found, true
	}
	return ColumnStats{}, false
}

func defaultColumnStats() ColumnStats {
	return ColumnStats{Distinct: 10, Min: 0, Max: 100}
}

// OrderKey is one component of a physical sort order.
type OrderKey struct {
	Column ColumnRef
	Desc   bool
}

func Asc(col ColumnRef) OrderKey  { return OrderKey{Column: col} }
func Desc(col ColumnRef) OrderKey { return OrderKey{Column: col, Desc: true} }

func (k OrderKey) String() string {
	if k.Desc {
		return k.Column.String() + " DESC"
	}
	return k.Column.String() + " ASC"
}

// OrderSpec is an ordered list of sort keys.
type OrderSpec []OrderKey

func (o OrderSpec) String() string {
	parts := make([]string, len(o))
	for i := range o {
		parts[i] = o[i].String()
	}
	return "[" + strings.Join(parts, ", ") + "]"
}

// DistKind describes a physical data distribution.
type DistKind int

const (
	DistAny DistKind = iota
	DistSingleton
	DistHash
	DistReplicated
	DistRange
)

func (k DistKind) String() string {
	switch k {
	case DistAny:
		return "any"
	case DistSingleton:
		return "singleton"
	case DistHash:
		return "hash"
	case DistReplicated:
		return "replicated"
	case DistRange:
		return "range"
	default:
		return fmt.Sprintf("dist(%d)", int(k))
	}
}

// DistSpec describes the partitioning of a physical stream.  Columns are only
// meaningful for hash and range distributions.
type DistSpec struct {
	Kind    DistKind
	Columns []ColumnRef
}

func (d DistSpec) String() string {
	if d.Kind == DistAny {
		return "any"
	}
	parts := make([]string, len(d.Columns))
	for i := range d.Columns {
		parts[i] = d.Columns[i].String()
	}
	if len(parts) == 0 {
		return d.Kind.String()
	}
	return d.Kind.String() + "(" + strings.Join(parts, ",") + ")"
}

// DistHashOn builds a hash-distribution requirement.
func DistHashOn(columns ...ColumnRef) DistSpec {
	return DistSpec{Kind: DistHash, Columns: columns}
}

// SingletonDist returns a single-partition distribution.
func SingletonDist() DistSpec { return DistSpec{Kind: DistSingleton} }

// Props is a physical property set. The zero value means "no requirement".
type Props struct {
	Order OrderSpec
	Dist  DistSpec
}

func NoProps() Props { return Props{} }

// RequireOrder builds an order-only requirement.
func RequireOrder(keys ...OrderKey) Props {
	return Props{Order: append(OrderSpec(nil), keys...)}
}

// RequireDist builds a distribution-only requirement.
func RequireDist(dist DistSpec) Props {
	return Props{Dist: dist}
}

// Require builds a combined order/distribution requirement.
func Require(order OrderSpec, dist DistSpec) Props {
	return Props{Order: append(OrderSpec(nil), order...), Dist: dist}
}

func (p Props) IsEmpty() bool {
	return len(p.Order) == 0 && p.Dist.Kind == DistAny
}

func orderPrefixSatisfies(actual, required OrderSpec) bool {
	if len(required) == 0 {
		return true
	}
	if len(actual) < len(required) {
		return false
	}
	for i := range required {
		if !orderKeysMatch(actual[i], required[i]) {
			return false
		}
	}
	return true
}

func columnsMatch(a, b ColumnRef) bool {
	if a == b {
		return true
	}
	if a.Column != b.Column {
		return false
	}
	return a.Table == "" || b.Table == ""
}

func orderKeysMatch(a, b OrderKey) bool {
	return a.Desc == b.Desc && columnsMatch(a.Column, b.Column)
}

func distSatisfies(actual, required DistSpec) bool {
	if required.Kind == DistAny {
		return true
	}
	if actual.Kind != required.Kind || len(actual.Columns) != len(required.Columns) {
		return false
	}
	for i := range actual.Columns {
		if !columnsMatch(actual.Columns[i], required.Columns[i]) {
			return false
		}
	}
	return true
}

// Satisfies reports whether p provides every property in required.
func (p Props) Satisfies(required Props) bool {
	return orderPrefixSatisfies(p.Order, required.Order) &&
		distSatisfies(p.Dist, required.Dist)
}

func mergeProps(a, b Props) Props {
	out := a
	if len(b.Order) != 0 {
		out.Order = append(OrderSpec(nil), b.Order...)
	}
	if b.Dist.Kind != DistAny {
		out.Dist = b.Dist
	}
	return out
}

func (p Props) String() string {
	if p.IsEmpty() {
		return "props{}"
	}
	return fmt.Sprintf("order=%s dist=%s", p.Order, p.Dist)
}

// Cost is a disaggregated, deterministic cost estimate. Total is the only
// value used for comparisons by the optimizer.
type Cost struct {
	Rows    float64
	Startup float64
	CPU     float64
	IO      float64
	Network float64
	Total   float64
}

func (c Cost) Add(other Cost) Cost {
	return Cost{
		Rows:    c.Rows,
		Startup: c.Startup + other.Startup,
		CPU:     c.CPU + other.CPU,
		IO:      c.IO + other.IO,
		Network: c.Network + other.Network,
		Total:   c.Total + other.Total,
	}
}

func nonNegative(v float64) float64 {
	if math.IsNaN(v) || math.IsInf(v, -1) || v < 0 {
		return 0
	}
	return v
}

// LogicalOp identifies a logical operator.
type LogicalOp int

const (
	LogicalScan LogicalOp = iota + 1
	LogicalFilter
	LogicalProject
	LogicalInnerJoin
	LogicalAggregate
)

func (o LogicalOp) String() string {
	switch o {
	case LogicalScan:
		return "Scan"
	case LogicalFilter:
		return "Filter"
	case LogicalProject:
		return "Project"
	case LogicalInnerJoin:
		return "InnerJoin"
	case LogicalAggregate:
		return "Aggregate"
	default:
		return fmt.Sprintf("LogicalOp(%d)", int(o))
	}
}

// AggregateCall is one aggregate expression.
type AggregateCall struct {
	Function string
	Column   ColumnRef
	Alias    ColumnRef
}

func Count(col ColumnRef) AggregateCall { return AggregateCall{Function: "count", Column: col} }
func Sum(col ColumnRef) AggregateCall   { return AggregateCall{Function: "sum", Column: col} }
func Min(col ColumnRef) AggregateCall   { return AggregateCall{Function: "min", Column: col} }
func Max(col ColumnRef) AggregateCall   { return AggregateCall{Function: "max", Column: col} }
func Avg(col ColumnRef) AggregateCall   { return AggregateCall{Function: "avg", Column: col} }

// As names an aggregate output.
func (a AggregateCall) As(alias ColumnRef) AggregateCall {
	a.Alias = alias
	return a
}

func (a AggregateCall) String() string {
	s := a.Function + "(" + a.Column.String() + ")"
	if a.Alias.Column != "" || a.Alias.Table != "" {
		s += " AS " + a.Alias.String()
	}
	return s
}

// LogicalExpr is the public, immutable expression tree accepted by Memo.Insert.
// A logical property or rule-friendly subset is represented by Children.
type LogicalExpr struct {
	Op         LogicalOp
	Table      string
	Predicate  *Predicate
	Columns    []ColumnRef
	GroupBy    []ColumnRef
	Aggregates []AggregateCall
	Children   []*LogicalExpr
}

// Scan creates a logical table scan.
func Scan(table string) *LogicalExpr {
	return &LogicalExpr{Op: LogicalScan, Table: table}
}

// Filter creates a logical filter.
func Filter(child *LogicalExpr, predicate *Predicate) *LogicalExpr {
	return &LogicalExpr{Op: LogicalFilter, Predicate: predicate, Children: []*LogicalExpr{child}}
}

// Project creates a logical projection.
func Project(child *LogicalExpr, columns ...ColumnRef) *LogicalExpr {
	return &LogicalExpr{Op: LogicalProject, Columns: columns, Children: []*LogicalExpr{child}}
}

// InnerJoin creates a logical inner join. The predicate may be nil for a
// cross product.
func InnerJoin(left, right *LogicalExpr, predicate *Predicate) *LogicalExpr {
	return &LogicalExpr{
		Op:        LogicalInnerJoin,
		Predicate: predicate,
		Children:  []*LogicalExpr{left, right},
	}
}

// Aggregate creates a logical grouping/aggregation.
func Aggregate(child *LogicalExpr, groupBy []ColumnRef, aggregates ...AggregateCall) *LogicalExpr {
	return &LogicalExpr{
		Op:         LogicalAggregate,
		GroupBy:    groupBy,
		Aggregates: aggregates,
		Children:   []*LogicalExpr{child},
	}
}

func (e *LogicalExpr) clone() *LogicalExpr {
	if e == nil {
		return nil
	}
	out := *e
	out.Columns = append([]ColumnRef(nil), e.Columns...)
	out.GroupBy = append([]ColumnRef(nil), e.GroupBy...)
	out.Aggregates = append([]AggregateCall(nil), e.Aggregates...)
	out.Children = append([]*LogicalExpr(nil), e.Children...)
	return &out
}

// GroupID is a Memo equivalence-class identifier. Zero is invalid.
type GroupID int

// ExprID is a stable GroupExpression identifier.
type ExprID int

// GroupExpression is one logical expression whose children are Memo groups.
type GroupExpression struct {
	ID         ExprID
	Group      GroupID
	Op         LogicalOp
	Table      string
	Predicate  *Predicate
	Columns    []ColumnRef
	GroupBy    []ColumnRef
	Aggregates []AggregateCall
	Children   []GroupID

	applied map[string]bool
}

// AppliedRules returns the exploration rules already applied to this
// expression. The map is copied for safe inspection.
func (e *GroupExpression) AppliedRules() map[string]bool {
	out := make(map[string]bool, len(e.applied))
	for k, v := range e.applied {
		out[k] = v
	}
	return out
}

func (e *GroupExpression) String() string {
	parts := []string{e.Op.String()}
	if e.Table != "" {
		parts = append(parts, e.Table)
	}
	if e.Predicate != nil {
		parts = append(parts, "on "+e.Predicate.String())
	}
	kids := make([]string, len(e.Children))
	for i, c := range e.Children {
		kids[i] = fmt.Sprintf("g%d", c)
	}
	if len(kids) != 0 {
		parts = append(parts, "("+strings.Join(kids, ", ")+")")
	}
	return strings.Join(parts, " ")
}

// PhysicalOp identifies a physical operator.
type PhysicalOp int

const (
	SeqScan PhysicalOp = iota + 101
	IndexScan
	HashJoin
	MergeJoin
	Sort
	HashAgg
	StreamAgg
	Exchange
	PhysFilter
	PhysProject
)

func (o PhysicalOp) String() string {
	switch o {
	case SeqScan:
		return "SeqScan"
	case IndexScan:
		return "IndexScan"
	case HashJoin:
		return "HashJoin"
	case MergeJoin:
		return "MergeJoin"
	case Sort:
		return "Sort"
	case HashAgg:
		return "HashAgg"
	case StreamAgg:
		return "StreamAgg"
	case Exchange:
		return "Exchange"
	case PhysFilter:
		return "Filter"
	case PhysProject:
		return "Project"
	default:
		return fmt.Sprintf("PhysicalOp(%d)", int(o))
	}
}

// PhysicalExpr is a physical implementation of a Memo group expression.
type PhysicalExpr struct {
	Op         PhysicalOp
	Table      string
	Index      string
	Predicate  *Predicate
	Columns    []ColumnRef
	GroupBy    []ColumnRef
	Aggregates []AggregateCall
	Children   []GroupID
	Order      OrderSpec
	Dist       DistSpec
}

// Plan is a physical plan selected by the optimizer. Children are ordered
// according to the operator (for joins, child zero is the build/left side).
type Plan struct {
	Op         PhysicalOp
	Group      GroupID
	Table      string
	Index      string
	Predicate  *Predicate
	Columns    []ColumnRef
	GroupBy    []ColumnRef
	Aggregates []AggregateCall
	Children   []*Plan
	Props      Props
	Rows       float64
	Cost       Cost
}

// TotalCost is the total estimated cost of the plan.
func (p *Plan) TotalCost() float64 {
	if p == nil {
		return math.Inf(1)
	}
	return p.Cost.Total
}

// Walk visits the plan pre-order.
func (p *Plan) Walk(fn func(*Plan)) {
	if p == nil {
		return
	}
	fn(p)
	for _, child := range p.Children {
		child.Walk(fn)
	}
}

// HasOperator reports whether the plan contains op.
func (p *Plan) HasOperator(op PhysicalOp) bool {
	found := false
	p.Walk(func(n *Plan) {
		if n.Op == op {
			found = true
		}
	})
	return found
}

// Find returns the first plan node with op.
func (p *Plan) Find(op PhysicalOp) *Plan {
	var found *Plan
	p.Walk(func(n *Plan) {
		if found == nil && n.Op == op {
			found = n
		}
	})
	return found
}

func (p *Plan) String() string {
	var b strings.Builder
	var write func(*Plan, int)
	write = func(n *Plan, depth int) {
		if n == nil {
			return
		}
		indent := strings.Repeat("  ", depth)
		fmt.Fprintf(&b, "%s%s", indent, n.Op)
		if n.Table != "" {
			fmt.Fprintf(&b, "(%s", n.Table)
			if n.Index != "" {
				fmt.Fprintf(&b, " using %s", n.Index)
			}
			b.WriteByte(')')
		}
		if n.Predicate != nil {
			fmt.Fprintf(&b, " on %s", n.Predicate)
		}
		if len(n.Props.Order) != 0 {
			fmt.Fprintf(&b, " order=%s", n.Props.Order)
		}
		if n.Props.Dist.Kind != DistAny {
			fmt.Fprintf(&b, " dist=%s", n.Props.Dist)
		}
		fmt.Fprintf(&b, " rows=%.2f cost=%.2f\n", n.Rows, n.Cost.Total)
		for _, child := range n.Children {
			write(child, depth+1)
		}
	}
	write(p, 0)
	return strings.TrimRight(b.String(), "\n")
}

func sortedColumns(cols []ColumnRef) []ColumnRef {
	out := append([]ColumnRef(nil), cols...)
	sort.Slice(out, func(i, j int) bool { return out[i].String() < out[j].String() })
	return out
}
