package cascades

import (
	"errors"
	"fmt"
	"math"
	"sort"
	"strings"
)

var (
	// ErrNoPlan means no physical plan can satisfy the requested properties.
	ErrNoPlan = errors.New("cascades: no physical plan satisfies the request")
	// ErrCostUpperBound means every plan exceeded the supplied cost cap.
	ErrCostUpperBound = errors.New("cascades: cost upper bound exceeded")
)

// NoCostBound disables branch-and-bound.
var NoCostBound = math.Inf(1)

// Optimizer owns a Memo and performs top-down, property-aware planning.
type Optimizer struct {
	Memo *Memo
}

// NewOptimizer creates an optimizer and an empty memo.
func NewOptimizer(catalog *Catalog) *Optimizer {
	return &Optimizer{Memo: NewMemo(catalog)}
}

// NewOptimizerWithMemo wraps an existing memo.
func NewOptimizerWithMemo(memo *Memo) *Optimizer {
	if memo == nil {
		memo = NewMemo(nil)
	}
	return &Optimizer{Memo: memo}
}

// Optimize inserts root, explores to a fixed point, and returns the cheapest
// physical plan satisfying required. A non-positive or NaN upperBound means no
// bound; a finite bound performs exact branch-and-bound over total plan cost.
func (o *Optimizer) Optimize(root *LogicalExpr, required Props, upperBound float64) (*Plan, error) {
	if o == nil {
		return nil, fmt.Errorf("cascades: nil optimizer")
	}
	if o.Memo == nil {
		o.Memo = NewMemo(nil)
	}
	if root == nil {
		return nil, ErrNoPlan
	}
	g := o.Memo.Insert(root)
	return o.OptimizeGroup(g, required, upperBound)
}

// OptimizeExpr optimizes an expression with no required physical properties.
func (o *Optimizer) OptimizeExpr(root *LogicalExpr) (*Plan, error) {
	return o.Optimize(root, NoProps(), NoCostBound)
}

// OptimizeNoPrune is an explicit exhaustive optimization.
func (o *Optimizer) OptimizeNoPrune(root *LogicalExpr, required Props) (*Plan, error) {
	return o.Optimize(root, required, NoCostBound)
}

// OptimizeGroup plans an existing Memo group.
func (o *Optimizer) OptimizeGroup(group GroupID, required Props, upperBound float64) (*Plan, error) {
	if o == nil || o.Memo == nil {
		return nil, ErrNoPlan
	}
	m := o.Memo
	gid := m.Find(group)
	if gid == 0 || m.canonicalGroup(gid) == nil {
		return nil, fmt.Errorf("cascades: unknown group %d", group)
	}
	required = cloneProps(required)
	bound := normalizeBound(upperBound)
	m.Explore()
	m.GeneratePhysical()

	s := &search{
		optimizer: o,
		memo:      m,
		cache:     make(map[optKey]cacheEntry),
		visiting:  make(map[optKey]bool),
	}
	plan, _ := s.optimizeGroup(gid, required, bound)
	if plan != nil {
		return plan, nil
	}
	if !math.IsInf(bound, 1) {
		// Distinguish an impossible property request from a too-small budget.
		s2 := &search{
			optimizer: o,
			memo:      m,
			cache:     make(map[optKey]cacheEntry),
			visiting:  make(map[optKey]bool),
		}
		if exhaustive, _ := s2.optimizeGroup(gid, required, NoCostBound); exhaustive != nil {
			return nil, ErrCostUpperBound
		}
	}
	return nil, ErrNoPlan
}

// OptimizeQuery is a one-shot convenience entry point.
func OptimizeQuery(root *LogicalExpr, catalog *Catalog, required Props, upperBound float64) (*Plan, error) {
	return NewOptimizer(catalog).Optimize(root, required, upperBound)
}

func normalizeBound(bound float64) float64 {
	if math.IsNaN(bound) || bound <= 0 {
		return NoCostBound
	}
	return bound
}

func cloneProps(p Props) Props {
	return Props{
		Order: append(OrderSpec(nil), p.Order...),
		Dist: DistSpec{
			Kind:    p.Dist.Kind,
			Columns: append([]ColumnRef(nil), p.Dist.Columns...),
		},
	}
}

type optKey struct {
	group GroupID
	props string
}

type cacheEntry struct {
	plan     *Plan
	complete bool
}

type search struct {
	optimizer *Optimizer
	memo      *Memo
	cache     map[optKey]cacheEntry
	visiting  map[optKey]bool
}

func propsKey(p Props) string {
	var b strings.Builder
	for _, k := range p.Order {
		b.WriteString(k.Column.String())
		if k.Desc {
			b.WriteString(" desc")
		} else {
			b.WriteString(" asc")
		}
		b.WriteByte(';')
	}
	b.WriteString("|")
	b.WriteString(fmt.Sprintf("%d:", int(p.Dist.Kind)))
	for _, c := range p.Dist.Columns {
		b.WriteString(c.String())
		b.WriteByte(',')
	}
	return b.String()
}

// optimizeGroup returns (plan, complete). complete is false when a finite cap
// prevented proving that the returned plan is globally optimal.
func (s *search) optimizeGroup(group GroupID, required Props, upperBound float64) (*Plan, bool) {
	gid := s.memo.Find(group)
	g := s.memo.canonicalGroup(gid)
	if g == nil {
		return nil, true
	}
	required = cloneProps(required)
	key := optKey{group: gid, props: propsKey(required)}
	if entry, ok := s.cache[key]; ok && entry.complete {
		if entry.plan == nil {
			return nil, true
		}
		if entry.plan.Cost.Total <= upperBound+1e-9 {
			return clonePlan(entry.plan), true
		}
		return nil, true
	}
	if s.visiting[key] {
		return nil, false
	}
	s.visiting[key] = true
	defer delete(s.visiting, key)

	s.memo.GeneratePhysical()
	physical := append([]*PhysicalExpr(nil), g.Physical...)
	sort.SliceStable(physical, func(i, j int) bool {
		return physicalKey(physical[i]) < physicalKey(physical[j])
	})

	var best *Plan
	complete := true
	for _, phys := range physical {
		limit := upperBound
		if best != nil && best.Cost.Total < limit {
			limit = best.Cost.Total
		}

		var direct *Plan
		var directComplete bool
		if required.IsEmpty() {
			direct, directComplete = s.buildExprPlan(gid, phys, NoProps(), limit)
		} else {
			direct, directComplete = s.buildExprPlan(gid, phys, required, limit)
		}
		if !directComplete {
			complete = false
		}
		if direct != nil && direct.Cost.Total <= upperBound+1e-9 {
			best = betterPlan(best, direct)
		}

		if !required.IsEmpty() {
			base, baseComplete := s.buildExprPlan(gid, phys, NoProps(), limit)
			if !baseComplete {
				complete = false
			}
			if base != nil {
				enforced := s.enforce(base, required, gid)
				if enforced != nil && enforced.Cost.Total <= upperBound+1e-9 {
					best = betterPlan(best, enforced)
				}
			}
		}
	}
	if best == nil && (!math.IsInf(upperBound, 1)) {
		complete = false
	}
	s.cache[key] = cacheEntry{plan: clonePlan(best), complete: complete}
	return best, complete
}

func physicalKey(p *PhysicalExpr) string {
	if p == nil {
		return ""
	}
	var b strings.Builder
	fmt.Fprintf(&b, "%03d|%s|%s|", int(p.Op), p.Table, p.Index)
	b.WriteString(predicateKey(p.Predicate))
	b.WriteString("|")
	for _, c := range p.Children {
		fmt.Fprintf(&b, "%d,", c)
	}
	for _, k := range p.Order {
		b.WriteString(k.Column.String())
		if k.Desc {
			b.WriteByte('d')
		}
		b.WriteByte(',')
	}
	return b.String()
}

func (s *search) buildExprPlan(group GroupID, phys *PhysicalExpr, target Props, upperBound float64) (*Plan, bool) {
	if phys == nil {
		return nil, true
	}
	m := s.memo
	childReqs := make([]Props, len(phys.Children))
	switch phys.Op {
	case PhysFilter, PhysProject:
		for i := range childReqs {
			childReqs[i] = mergeProps(childReqs[i], target)
		}
	case MergeJoin:
		leftCols := map[ColumnRef]bool{}
		rightCols := map[ColumnRef]bool{}
		if len(phys.Children) == 2 {
			leftCols = m.columnSet(phys.Children[0])
			rightCols = m.columnSet(phys.Children[1])
		}
		leftOrder, rightOrder, ok := joinKeyOrders(phys.Predicate, leftCols, rightCols)
		if !ok || len(phys.Children) != 2 {
			return nil, true
		}
		childReqs[0] = RequireOrder(leftOrder...)
		childReqs[1] = RequireOrder(rightOrder...)
	case StreamAgg:
		if len(phys.Children) == 1 {
			childReqs[0] = RequireOrder(orderKeysFor(phys.GroupBy)...)
		}
	}

	childPlans := make([]*Plan, len(phys.Children))
	spent := 0.0
	complete := true
	for i, child := range phys.Children {
		remaining := upperBound - spent
		if remaining < -1e-9 {
			return nil, false
		}
		cp, cpComplete := s.optimizeGroup(child, childReqs[i], remaining)
		if !cpComplete {
			complete = false
		}
		if cp == nil {
			return nil, complete && math.IsInf(upperBound, 1)
		}
		childPlans[i] = cp
		spent += cp.Cost.Total
		if spent > upperBound+1e-9 {
			return nil, complete && math.IsInf(upperBound, 1)
		}
	}

	rows := m.Cardinality(group)
	local := localCost(phys, rows, childPlans)
	total := local
	for _, cp := range childPlans {
		total = total.Add(cp.Cost)
	}
	outputProps := physicalOutputProps(phys, childPlans, m)
	if !target.IsEmpty() && !outputProps.Satisfies(target) {
		return nil, complete
	}
	if total.Total > upperBound+1e-9 {
		return nil, complete && math.IsInf(upperBound, 1)
	}
	plan := &Plan{
		Op:         phys.Op,
		Group:      group,
		Table:      phys.Table,
		Index:      phys.Index,
		Predicate:  phys.Predicate,
		Columns:    append([]ColumnRef(nil), phys.Columns...),
		GroupBy:    append([]ColumnRef(nil), phys.GroupBy...),
		Aggregates: append([]AggregateCall(nil), phys.Aggregates...),
		Children:   childPlans,
		Props:      outputProps,
		Rows:       rows,
		Cost:       total,
	}
	return plan, complete
}

func localCost(p *PhysicalExpr, outputRows float64, children []*Plan) Cost {
	childRows := 0.0
	for _, c := range children {
		childRows += c.Rows
	}
	if outputRows < 0 || math.IsNaN(outputRows) {
		outputRows = 0
	}
	var c Cost
	c.Rows = outputRows
	switch p.Op {
	case SeqScan:
		c.IO = nonNegative(outputRows)
		c.CPU = nonNegative(outputRows) * 0.02
	case IndexScan:
		c.IO = nonNegative(outputRows) * 0.60
		c.CPU = nonNegative(outputRows) * 0.50
		c.Startup = 2
	case PhysFilter:
		c.CPU = nonNegative(childRows) * 0.02
	case PhysProject:
		c.CPU = nonNegative(childRows) * 0.01
	case HashJoin:
		build, probe := 0.0, 0.0
		if len(children) == 2 {
			build, probe = nonNegative(children[0].Rows), nonNegative(children[1].Rows)
		}
		c.CPU = build*0.15 + probe*0.08 + nonNegative(outputRows)*0.01
		c.Startup = 5
	case MergeJoin:
		c.CPU = nonNegative(childRows)*0.03 + nonNegative(outputRows)*0.005
		c.Startup = 1
	case HashAgg:
		c.CPU = nonNegative(childRows)*0.15 + nonNegative(outputRows)*0.01
		c.Startup = 2
	case StreamAgg:
		c.CPU = nonNegative(childRows)*0.03 + nonNegative(outputRows)*0.002
	case Sort:
		n := nonNegative(childRows)
		c.CPU = n*math.Log2(n+1)*0.08 + n*0.02
	case Exchange:
		c.Network = nonNegative(childRows) * 0.12
	default:
		c.CPU = nonNegative(childRows) * 0.01
	}
	c.Total = c.Startup + c.CPU + c.IO + c.Network
	return c
}

func physicalOutputProps(p *PhysicalExpr, children []*Plan, m *Memo) Props {
	switch p.Op {
	case IndexScan:
		return Props{Order: append(OrderSpec(nil), p.Order...)}
	case PhysFilter, PhysProject:
		if len(children) == 1 {
			return cloneProps(children[0].Props)
		}
	case MergeJoin:
		if len(children) == 2 {
			leftOrder, _, ok := joinKeyOrders(p.Predicate, m.columnSet(p.Children[0]), m.columnSet(p.Children[1]))
			if ok {
				return Props{Order: leftOrder}
			}
		}
	case StreamAgg:
		groupBy := make([]ColumnRef, len(p.GroupBy))
		for i, c := range p.GroupBy {
			if len(p.Children) == 1 {
				c = resolveColumn(c, m.columnSet(p.Children[0]))
			}
			groupBy[i] = c
		}
		return Props{Order: orderKeysFor(groupBy)}
	}
	return Props{}
}

func (s *search) enforce(plan *Plan, required Props, group GroupID) *Plan {
	if plan == nil {
		return nil
	}
	required = cloneProps(required)
	if plan.Props.Satisfies(required) {
		return plan
	}
	out := plan
	if !orderPrefixSatisfies(out.Props.Order, required.Order) {
		cost := localCost(&PhysicalExpr{Op: Sort}, out.Rows, []*Plan{out})
		dist := out.Props.Dist
		out = &Plan{
			Op:       Sort,
			Group:    group,
			Children: []*Plan{out},
			Props: Props{
				Order: append(OrderSpec(nil), required.Order...),
				Dist:  dist,
			},
			Rows: plan.Rows,
			Cost: plan.Cost.Add(cost),
		}
	}
	if !distSatisfies(out.Props.Dist, required.Dist) {
		cost := localCost(&PhysicalExpr{Op: Exchange}, out.Rows, []*Plan{out})
		out = &Plan{
			Op:       Exchange,
			Group:    group,
			Children: []*Plan{out},
			Props: Props{
				Order: append(OrderSpec(nil), out.Props.Order...),
				Dist: DistSpec{
					Kind:    required.Dist.Kind,
					Columns: append([]ColumnRef(nil), required.Dist.Columns...),
				},
			},
			Rows: plan.Rows,
			Cost: out.Cost.Add(cost),
		}
	}
	return out
}

func betterPlan(a, b *Plan) *Plan {
	if a == nil {
		return b
	}
	if b == nil {
		return a
	}
	const epsilon = 1e-9
	if b.Cost.Total < a.Cost.Total-epsilon {
		return b
	}
	if a.Cost.Total < b.Cost.Total-epsilon {
		return a
	}
	if planKey(b) < planKey(a) {
		return b
	}
	return a
}

func planKey(p *Plan) string {
	if p == nil {
		return "~"
	}
	var b strings.Builder
	b.WriteString(p.Op.String())
	b.WriteByte('|')
	b.WriteString(p.Table)
	b.WriteByte('|')
	b.WriteString(p.Index)
	b.WriteByte('|')
	b.WriteString(p.Predicate.Canonical())
	b.WriteByte('|')
	for _, c := range p.Children {
		b.WriteString(planKey(c))
		b.WriteByte(';')
	}
	return b.String()
}

func clonePlan(p *Plan) *Plan {
	if p == nil {
		return nil
	}
	out := *p
	out.Columns = append([]ColumnRef(nil), p.Columns...)
	out.GroupBy = append([]ColumnRef(nil), p.GroupBy...)
	out.Aggregates = append([]AggregateCall(nil), p.Aggregates...)
	out.Props = cloneProps(p.Props)
	out.Children = make([]*Plan, len(p.Children))
	for i, c := range p.Children {
		out.Children[i] = clonePlan(c)
	}
	return &out
}

func joinKeyOrders(p *Predicate, leftCols, rightCols map[ColumnRef]bool) (OrderSpec, OrderSpec, bool) {
	pairs := joinKeys(p)
	if len(pairs) == 0 {
		return nil, nil, false
	}
	type keyPair struct {
		left  ColumnRef
		right ColumnRef
	}
	out := make([]keyPair, 0, len(pairs))
	for _, pair := range pairs {
		a, b := pair[0], pair[1]
		switch {
		case columnAvailable(leftCols, a) && columnAvailable(rightCols, b):
			out = append(out, keyPair{left: resolveColumn(a, leftCols), right: resolveColumn(b, rightCols)})
		case columnAvailable(leftCols, b) && columnAvailable(rightCols, a):
			out = append(out, keyPair{left: resolveColumn(b, leftCols), right: resolveColumn(a, rightCols)})
		}
	}
	if len(out) == 0 {
		return nil, nil, false
	}
	sort.SliceStable(out, func(i, j int) bool {
		return out[i].left.String() < out[j].left.String()
	})
	left := make(OrderSpec, len(out))
	right := make(OrderSpec, len(out))
	for i, pair := range out {
		left[i] = OrderKey{Column: pair.left}
		right[i] = OrderKey{Column: pair.right}
	}
	return left, right, true
}

func resolveColumn(ref ColumnRef, available map[ColumnRef]bool) ColumnRef {
	if available[ref] {
		return ref
	}
	var best ColumnRef
	found := false
	for c := range available {
		if c.Column == ref.Column && (ref.Table == "" || c.Table == ref.Table) {
			if !found || c.String() < best.String() {
				best = c
				found = true
			}
		}
	}
	if found {
		return best
	}
	return ref
}

func orderKeysFor(columns []ColumnRef) OrderSpec {
	out := make(OrderSpec, len(columns))
	for i, c := range columns {
		out[i] = OrderKey{Column: c}
	}
	return out
}
