package cascades

// Convenience aliases for integrations that use longer operator names.
const (
	LogicalJoin = LogicalInnerJoin
	LogicalAgg  = LogicalAggregate

	PhysicalFilter  = PhysFilter
	PhysicalProject = PhysProject
)

// MergeGroup is an alias for MergeGroups.
func (m *Memo) MergeGroup(a, b GroupID) GroupID { return m.MergeGroups(a, b) }

// Merge is an alias for MergeGroups.
func (m *Memo) Merge(a, b GroupID) GroupID { return m.MergeGroups(a, b) }

// FindGroup resolves a group merge alias.
func (m *Memo) FindGroup(group GroupID) GroupID { return m.Find(group) }

// NumGroups returns the number of live equivalence classes.
func (m *Memo) NumGroups() int { return len(m.groups) }

// GroupExpressions returns a copy of a group's logical expressions.
func (m *Memo) GroupExpressions(group GroupID) []*GroupExpression {
	g := m.canonicalGroup(group)
	if g == nil {
		return nil
	}
	return append([]*GroupExpression(nil), g.Expressions...)
}

// PhysicalExpressions returns a copy of a group's physical alternatives.
func (m *Memo) PhysicalExpressions(group GroupID) []*PhysicalExpr {
	return append([]*PhysicalExpr(nil), m.Physical(group)...)
}

// Optimize is a one-shot entry point mirroring Optimizer.Optimize.
func Optimize(root *LogicalExpr, catalog *Catalog, required Props, upperBound float64) (*Plan, error) {
	return OptimizeQuery(root, catalog, required, upperBound)
}

// OptimizeGroup plans a group using this memo's catalog.
func (m *Memo) OptimizeGroup(group GroupID, required Props, upperBound float64) (*Plan, error) {
	return NewOptimizerWithMemo(m).OptimizeGroup(group, required, upperBound)
}

// Optimize inserts root into this memo and plans it.
func (m *Memo) Optimize(root *LogicalExpr, required Props, upperBound float64) (*Plan, error) {
	return NewOptimizerWithMemo(m).Optimize(root, required, upperBound)
}
