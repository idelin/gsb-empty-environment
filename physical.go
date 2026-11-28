package cascades

import (
	"fmt"
	"sort"
)

// GeneratePhysical materializes all physical implementation expressions for
// every live logical group. It is idempotent until a group merge or catalog
// change invalidates the physical cache.
func (m *Memo) GeneratePhysical() {
	if m == nil {
		return
	}
	m.ensure()
	for _, g := range m.Groups() {
		if m.canonicalGroup(g.ID) == nil {
			continue
		}
		if g.physicalGenerated {
			continue
		}
		g.Physical = []*PhysicalExpr{}
		for _, e := range append([]*GroupExpression(nil), g.Expressions...) {
			m.implement(g, e)
		}
		g.physicalGenerated = true
	}
}

// Physical returns the physical alternatives of a group.
func (m *Memo) Physical(group GroupID) []*PhysicalExpr {
	g := m.canonicalGroup(group)
	if g == nil {
		return nil
	}
	m.GeneratePhysical()
	return g.Physical
}

func (m *Memo) implement(g *Group, e *GroupExpression) {
	add := func(p PhysicalExpr) {
		for _, existing := range g.Physical {
			if samePhysical(existing, &p) {
				return
			}
		}
		g.Physical = append(g.Physical, &p)
	}
	children := append([]GroupID(nil), e.Children...)
	for i := range children {
		children[i] = m.Find(children[i])
	}
	switch e.Op {
	case LogicalScan:
		add(PhysicalExpr{Op: SeqScan, Table: e.Table})
		if table := m.Catalog.Table(e.Table); table != nil {
			indexes := append([]Index(nil), table.Indexes...)
			sort.Slice(indexes, func(i, j int) bool { return indexes[i].Name < indexes[j].Name })
			for _, idx := range indexes {
				order := m.indexOrder(e.Table, idx)
				if len(order) == 0 {
					continue
				}
				add(PhysicalExpr{
					Op:    IndexScan,
					Table: e.Table,
					Index: idx.Name,
					Order: order,
				})
			}
		}
	case LogicalFilter:
		add(PhysicalExpr{
			Op:        PhysFilter,
			Predicate: e.Predicate,
			Children:  children,
		})
	case LogicalProject:
		add(PhysicalExpr{
			Op:       PhysProject,
			Columns:  e.Columns,
			Children: children,
		})
	case LogicalInnerJoin:
		add(PhysicalExpr{
			Op:        HashJoin,
			Predicate: e.Predicate,
			Children:  children,
		})
		if len(joinKeys(e.Predicate)) != 0 {
			add(PhysicalExpr{
				Op:        MergeJoin,
				Predicate: e.Predicate,
				Children:  children,
			})
		}
	case LogicalAggregate:
		add(PhysicalExpr{
			Op:         HashAgg,
			GroupBy:    e.GroupBy,
			Aggregates: e.Aggregates,
			Children:   children,
		})
		add(PhysicalExpr{
			Op:         StreamAgg,
			GroupBy:    e.GroupBy,
			Aggregates: e.Aggregates,
			Children:   children,
		})
	}
}

func (m *Memo) indexOrder(table string, idx Index) OrderSpec {
	out := make(OrderSpec, 0, len(idx.Columns))
	for i, c := range idx.Columns {
		if c.Table == "" {
			c.Table = table
		}
		desc := false
		if i < len(idx.Descending) {
			desc = idx.Descending[i]
		}
		out = append(out, OrderKey{Column: c, Desc: desc})
	}
	return out
}

func samePhysical(a, b *PhysicalExpr) bool {
	if a == nil || b == nil {
		return a == b
	}
	if a.Op != b.Op || a.Table != b.Table || a.Index != b.Index {
		return false
	}
	if predicateKey(a.Predicate) != predicateKey(b.Predicate) {
		return false
	}
	if !sameColumns(a.Columns, b.Columns) || !sameColumns(a.GroupBy, b.GroupBy) {
		return false
	}
	if len(a.Aggregates) != len(b.Aggregates) {
		return false
	}
	for i := range a.Aggregates {
		if a.Aggregates[i] != b.Aggregates[i] {
			return false
		}
	}
	if len(a.Children) != len(b.Children) {
		return false
	}
	for i := range a.Children {
		if a.Children[i] != b.Children[i] {
			return false
		}
	}
	if len(a.Order) != len(b.Order) {
		return false
	}
	for i := range a.Order {
		if a.Order[i] != b.Order[i] {
			return false
		}
	}
	return distSatisfies(a.Dist, b.Dist) && distSatisfies(b.Dist, a.Dist)
}

func predicateKey(p *Predicate) string {
	if p == nil {
		return ""
	}
	return p.canonical()
}

func sameColumns(a, b []ColumnRef) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

// String renders physical alternatives for debugging.
func (p *PhysicalExpr) String() string {
	if p == nil {
		return "<nil>"
	}
	s := p.Op.String()
	if p.Table != "" {
		s += "(" + p.Table
		if p.Index != "" {
			s += " using " + p.Index
		}
		s += ")"
	}
	if len(p.Children) != 0 {
		s += fmt.Sprintf("%v", p.Children)
	}
	if len(p.Order) != 0 {
		s += " order=" + p.Order.String()
	}
	return s
}
