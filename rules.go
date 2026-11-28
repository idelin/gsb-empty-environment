package cascades

import (
	"sort"
)

type explorationRule struct {
	name  string
	apply func(*Memo, *GroupExpression)
}

var defaultExplorationRules = []explorationRule{
	{name: "filter-into-join", apply: ruleFilterIntoJoin},
	{name: "filter-into-project", apply: ruleFilterIntoProject},
	{name: "filter-merge", apply: ruleFilterMerge},
	{name: "filter-into-aggregate", apply: ruleFilterIntoAggregate},
	{name: "join-commutativity", apply: ruleJoinCommutativity},
	{name: "join-associativity-left", apply: ruleJoinAssociativityLeft},
	{name: "join-associativity-right", apply: ruleJoinAssociativityRight},
	{name: "join-bushy-repartition", apply: ruleJoinBushyRepartition},
	{name: "project-merge", apply: ruleProjectMerge},
	{name: "project-into-join", apply: ruleProjectIntoJoin},
}

// ExplorationRules returns the names of the built-in exploration rules.
func ExplorationRules() []string {
	out := make([]string, len(defaultExplorationRules))
	for i, r := range defaultExplorationRules {
		out[i] = r.name
	}
	return out
}

// Explore runs logical transformations to a fixed point. A given rule is
// invoked at most once for each GroupExpression, even if the expression moves
// to another group during a merge.
func (m *Memo) Explore() {
	if m == nil {
		return
	}
	m.ensure()
	for step := 0; step < m.MaxExplorationSteps; step++ {
		before := m.totalExpressionCount()
		mergesBefore := m.merges
		groups := m.Groups()
		for _, g := range groups {
			if m.canonicalGroup(g.ID) == nil {
				continue
			}
			exprs := append([]*GroupExpression(nil), g.Expressions...)
			for _, e := range exprs {
				if e == nil || !m.liveExpression(e) {
					continue
				}
				for _, rule := range defaultExplorationRules {
					if !m.liveExpression(e) {
						break
					}
					if e.applied[rule.name] {
						continue
					}
					e.applied[rule.name] = true
					m.noteRule(rule.name)
					rule.apply(m, e)
				}
			}
		}
		if m.totalExpressionCount() == before && m.merges == mergesBefore {
			return
		}
	}
}

// liveExpression reports whether e is still owned by its canonical group. A
// merge can remove duplicate expressions while an exploration pass still holds
// pointers to them; such stale pointers must never influence the Memo.
func (m *Memo) liveExpression(e *GroupExpression) bool {
	if e == nil {
		return false
	}
	g := m.canonicalGroup(e.Group)
	if g == nil {
		return false
	}
	for _, candidate := range g.Expressions {
		if candidate == e {
			return true
		}
	}
	return false
}

func (m *Memo) totalExpressionCount() int {
	total := 0
	for _, g := range m.groups {
		total += len(g.Expressions)
	}
	return total
}

func (m *Memo) addSpecTo(group GroupID, spec exprSpec) *GroupExpression {
	if m.canonicalGroup(group) == nil {
		return nil
	}
	return m.addSpec(group, spec)
}

func ruleFilterIntoJoin(m *Memo, e *GroupExpression) {
	if e.Op != LogicalFilter || e.Predicate == nil || len(e.Children) != 1 {
		return
	}
	joinGroup := m.canonicalGroup(e.Children[0])
	if joinGroup == nil {
		return
	}
	if join := firstExprOfOp(m, e.Children[0], LogicalInnerJoin); join != nil {
		leftCols := m.columnSet(join.Children[0])
		rightCols := m.columnSet(join.Children[1])
		var leftPreds, rightPreds, crossPreds, residual []*Predicate
		for _, p := range e.Predicate.Conjuncts() {
			refs := p.References()
			switch {
			case len(refs) == 0:
				residual = append(residual, p)
			case p.referencesOnly(leftCols):
				leftPreds = append(leftPreds, p)
			case p.referencesOnly(rightCols):
				rightPreds = append(rightPreds, p)
			default:
				leftHas, rightHas := false, false
				for _, ref := range refs {
					if columnAvailable(leftCols, ref) {
						leftHas = true
					}
					if columnAvailable(rightCols, ref) {
						rightHas = true
					}
				}
				if leftHas && rightHas {
					crossPreds = append(crossPreds, p)
				} else {
					residual = append(residual, p)
				}
			}
		}
		leftGroup := join.Children[0]
		if leftPred := And(leftPreds...); leftPred != nil {
			leftGroup = m.ensureGroup(exprSpec{
				Op:        LogicalFilter,
				Predicate: leftPred,
				Children:  []GroupID{leftGroup},
			})
		}
		rightGroup := join.Children[1]
		if rightPred := And(rightPreds...); rightPred != nil {
			rightGroup = m.ensureGroup(exprSpec{
				Op:        LogicalFilter,
				Predicate: rightPred,
				Children:  []GroupID{rightGroup},
			})
		}
		joinPred := And(join.Predicate, And(crossPreds...))
		newJoin := exprSpec{
			Op:        LogicalInnerJoin,
			Predicate: joinPred,
			Children:  []GroupID{leftGroup, rightGroup},
		}
		if rem := And(residual...); rem != nil {
			g := m.ensureGroup(newJoin)
			m.addSpecTo(e.Group, exprSpec{
				Op:        LogicalFilter,
				Predicate: rem,
				Children:  []GroupID{g},
			})
		} else {
			m.addSpecTo(e.Group, newJoin)
		}
	}
}

func ruleFilterIntoProject(m *Memo, e *GroupExpression) {
	if e.Op != LogicalFilter || e.Predicate == nil || len(e.Children) != 1 {
		return
	}
	projectGroup := m.canonicalGroup(e.Children[0])
	if projectGroup == nil {
		return
	}
	if project := firstExprOfOp(m, e.Children[0], LogicalProject); project != nil {
		if len(project.Children) != 1 {
			return
		}
		available := m.columnSet(project.Children[0])
		if len(project.Columns) != 0 {
			available = make(map[ColumnRef]bool, len(project.Columns))
			for _, c := range project.Columns {
				available[c] = true
			}
		}
		if !e.Predicate.referencesOnly(available) {
			return
		}
		filtered := m.ensureGroup(exprSpec{
			Op:        LogicalFilter,
			Predicate: e.Predicate,
			Children:  []GroupID{project.Children[0]},
		})
		m.addSpecTo(e.Group, exprSpec{
			Op:      LogicalProject,
			Columns: project.Columns,
			Children: []GroupID{
				filtered,
			},
		})
	}
}

func ruleFilterMerge(m *Memo, e *GroupExpression) {
	if e.Op != LogicalFilter || e.Predicate == nil || len(e.Children) != 1 {
		return
	}
	innerGroup := m.canonicalGroup(e.Children[0])
	if innerGroup == nil {
		return
	}
	if inner := firstExprOfOp(m, e.Children[0], LogicalFilter); inner != nil {
		if len(inner.Children) != 1 {
			return
		}
		m.addSpecTo(e.Group, exprSpec{
			Op:        LogicalFilter,
			Predicate: And(inner.Predicate, e.Predicate),
			Children:  []GroupID{inner.Children[0]},
		})
	}
}

func ruleFilterIntoAggregate(m *Memo, e *GroupExpression) {
	if e.Op != LogicalFilter || e.Predicate == nil || len(e.Children) != 1 {
		return
	}
	aggGroup := m.canonicalGroup(e.Children[0])
	if aggGroup == nil {
		return
	}
	if agg := firstExprOfOp(m, e.Children[0], LogicalAggregate); agg != nil {
		if len(agg.Children) != 1 {
			return
		}
		available := make(map[ColumnRef]bool, len(agg.GroupBy))
		for _, c := range agg.GroupBy {
			available[c] = true
		}
		if !e.Predicate.referencesOnly(available) {
			return
		}
		filtered := m.ensureGroup(exprSpec{
			Op:        LogicalFilter,
			Predicate: e.Predicate,
			Children:  []GroupID{agg.Children[0]},
		})
		m.addSpecTo(e.Group, exprSpec{
			Op:         LogicalAggregate,
			GroupBy:    agg.GroupBy,
			Aggregates: agg.Aggregates,
			Children:   []GroupID{filtered},
		})
	}
}

func ruleJoinCommutativity(m *Memo, e *GroupExpression) {
	if e.Op != LogicalInnerJoin || len(e.Children) != 2 {
		return
	}
	m.addSpecTo(e.Group, exprSpec{
		Op:        LogicalInnerJoin,
		Predicate: e.Predicate,
		Children:  []GroupID{e.Children[1], e.Children[0]},
	})
}

func ruleJoinAssociativityLeft(m *Memo, e *GroupExpression) {
	if e.Op != LogicalInnerJoin || len(e.Children) != 2 {
		return
	}
	leftGroup := m.canonicalGroup(e.Children[0])
	if leftGroup == nil {
		return
	}
	if left := firstExprOfOp(m, e.Children[0], LogicalInnerJoin); left != nil {
		if len(left.Children) != 2 {
			return
		}
		predicates := append(e.Predicate.Conjuncts(), left.Predicate.Conjuncts()...)
		// (A join B) join C  ->  A join (B join C)
		m.rotateInner(e, left.Children[0], left.Children[1], e.Children[1], predicates)
		// (A join B) join C  ->  B join (A join C)
		m.rotateInner(e, left.Children[1], left.Children[0], e.Children[1], predicates)
	}
}

func ruleJoinAssociativityRight(m *Memo, e *GroupExpression) {
	if e.Op != LogicalInnerJoin || len(e.Children) != 2 {
		return
	}
	rightGroup := m.canonicalGroup(e.Children[1])
	if rightGroup == nil {
		return
	}
	if right := firstExprOfOp(m, e.Children[1], LogicalInnerJoin); right != nil {
		if len(right.Children) != 2 {
			return
		}
		predicates := append(e.Predicate.Conjuncts(), right.Predicate.Conjuncts()...)
		// A join (B join C)  ->  (A join B) join C
		m.rotateInner(e, e.Children[0], right.Children[0], right.Children[1], predicates)
		// A join (B join C)  ->  (A join C) join B
		m.rotateInner(e, e.Children[0], right.Children[1], right.Children[0], predicates)
	}
}

// ruleJoinBushyRepartition exchanges one grandchild across the two sides of a
// bushy tree. For four inputs this makes every top-level partition reachable,
// including (A join C) join (B join D), without a combinatorial leaf walk.
func ruleJoinBushyRepartition(m *Memo, e *GroupExpression) {
	if e.Op != LogicalInnerJoin || len(e.Children) != 2 {
		return
	}
	left := firstExprOfOp(m, e.Children[0], LogicalInnerJoin)
	right := firstExprOfOp(m, e.Children[1], LogicalInnerJoin)
	if left == nil || right == nil || len(left.Children) != 2 || len(right.Children) != 2 {
		return
	}
	predicates := append(e.Predicate.Conjuncts(), left.Predicate.Conjuncts()...)
	predicates = append(predicates, right.Predicate.Conjuncts()...)
	for i := 0; i < 2; i++ {
		for j := 0; j < 2; j++ {
			leftLeaf := left.Children[i]
			rightLeaf := right.Children[j]
			leftOther := left.Children[1-i]
			rightOther := right.Children[1-j]
			leftCols := make(map[ColumnRef]bool)
			for c := range m.columnSet(leftLeaf) {
				leftCols[c] = true
			}
			for c := range m.columnSet(rightLeaf) {
				leftCols[c] = true
			}
			rightCols := make(map[ColumnRef]bool)
			for c := range m.columnSet(leftOther) {
				rightCols[c] = true
			}
			for c := range m.columnSet(rightOther) {
				rightCols[c] = true
			}
			var leftPreds, rightPreds, topPreds []*Predicate
			seen := make(map[string]bool)
			for _, p := range predicates {
				if p == nil {
					continue
				}
				key := p.canonical()
				if seen[key] {
					continue
				}
				seen[key] = true
				switch {
				case len(p.References()) != 0 && p.referencesOnly(leftCols):
					leftPreds = append(leftPreds, p)
				case len(p.References()) != 0 && p.referencesOnly(rightCols):
					rightPreds = append(rightPreds, p)
				default:
					topPreds = append(topPreds, p)
				}
			}
			leftJoin := m.ensureGroup(exprSpec{
				Op:        LogicalInnerJoin,
				Predicate: And(leftPreds...),
				Children:  []GroupID{leftLeaf, rightLeaf},
			})
			rightJoin := m.ensureGroup(exprSpec{
				Op:        LogicalInnerJoin,
				Predicate: And(rightPreds...),
				Children:  []GroupID{leftOther, rightOther},
			})
			m.addSpecTo(e.Group, exprSpec{
				Op:        LogicalInnerJoin,
				Predicate: And(topPreds...),
				Children:  []GroupID{leftJoin, rightJoin},
			})
		}
	}
}

// rotateInner builds <outerLeaf> join (<innerLeft> join <innerRight>) and
// places each predicate in the lowest new join whose input exposes all of its
// columns. Remaining predicates stay at the top.
func (m *Memo) rotateInner(original *GroupExpression, outerLeaf, innerLeft, innerRight GroupID, predicates []*Predicate) {
	if m.canonicalGroup(original.Group) == nil {
		return
	}
	innerCols := make(map[ColumnRef]bool)
	for c := range m.columnSet(innerLeft) {
		innerCols[c] = true
	}
	for c := range m.columnSet(innerRight) {
		innerCols[c] = true
	}
	var innerPreds, topPreds []*Predicate
	seen := make(map[string]bool)
	for _, p := range predicates {
		if p == nil {
			continue
		}
		key := p.canonical()
		if seen[key] {
			continue
		}
		seen[key] = true
		if len(p.References()) != 0 && p.referencesOnly(innerCols) {
			innerPreds = append(innerPreds, p)
		} else {
			topPreds = append(topPreds, p)
		}
	}
	innerGroup := m.ensureGroup(exprSpec{
		Op:        LogicalInnerJoin,
		Predicate: And(innerPreds...),
		Children:  []GroupID{innerLeft, innerRight},
	})
	m.addSpecTo(original.Group, exprSpec{
		Op:        LogicalInnerJoin,
		Predicate: And(topPreds...),
		Children:  []GroupID{outerLeaf, innerGroup},
	})
}

func ruleProjectMerge(m *Memo, e *GroupExpression) {
	if e.Op != LogicalProject || len(e.Children) != 1 {
		return
	}
	innerGroup := m.canonicalGroup(e.Children[0])
	if innerGroup == nil {
		return
	}
	if inner := firstExprOfOp(m, e.Children[0], LogicalProject); inner != nil {
		if len(inner.Children) != 1 {
			return
		}
		if !projectSubset(e.Columns, inner.Columns) {
			return
		}
		columns := e.Columns
		if len(columns) == 0 {
			columns = inner.Columns
		}
		m.addSpecTo(e.Group, exprSpec{
			Op:       LogicalProject,
			Columns:  columns,
			Children: []GroupID{inner.Children[0]},
		})
	}
}

func projectSubset(outer, inner []ColumnRef) bool {
	if len(outer) == 0 {
		return true
	}
	if len(inner) == 0 {
		return false
	}
	have := make(map[ColumnRef]bool, len(inner))
	for _, c := range inner {
		have[c] = true
	}
	for _, c := range outer {
		if !have[c] {
			// Allow unqualified outer references to match one inner column.
			found := false
			for candidate := range have {
				if candidate.Column == c.Column && (c.Table == "" || candidate.Table == c.Table) {
					found = true
					break
				}
			}
			if !found {
				return false
			}
		}
	}
	return true
}

func ruleProjectIntoJoin(m *Memo, e *GroupExpression) {
	if e.Op != LogicalProject || len(e.Columns) == 0 || len(e.Children) != 1 {
		return
	}
	joinGroup := m.canonicalGroup(e.Children[0])
	if joinGroup == nil {
		return
	}
	if join := firstExprOfOp(m, e.Children[0], LogicalInnerJoin); join != nil {
		if len(join.Children) != 2 {
			return
		}
		required := append([]ColumnRef(nil), e.Columns...)
		if join.Predicate != nil {
			required = append(required, join.Predicate.References()...)
		}
		leftCols := m.columnSet(join.Children[0])
		rightCols := m.columnSet(join.Children[1])
		leftNeed := referencedColumnsIn(required, leftCols)
		rightNeed := referencedColumnsIn(required, rightCols)
		if len(leftNeed) == 0 || len(rightNeed) == 0 {
			return
		}
		leftGroup := join.Children[0]
		if len(leftNeed) < len(leftCols) {
			leftGroup = m.ensureGroup(exprSpec{
				Op:       LogicalProject,
				Columns:  leftNeed,
				Children: []GroupID{leftGroup},
			})
		}
		rightGroup := join.Children[1]
		if len(rightNeed) < len(rightCols) {
			rightGroup = m.ensureGroup(exprSpec{
				Op:       LogicalProject,
				Columns:  rightNeed,
				Children: []GroupID{rightGroup},
			})
		}
		newJoin := m.ensureGroup(exprSpec{
			Op:        LogicalInnerJoin,
			Predicate: join.Predicate,
			Children:  []GroupID{leftGroup, rightGroup},
		})
		m.addSpecTo(e.Group, exprSpec{
			Op:       LogicalProject,
			Columns:  e.Columns,
			Children: []GroupID{newJoin},
		})
	}
}

func firstExprOfOp(m *Memo, group GroupID, op LogicalOp) *GroupExpression {
	g := m.canonicalGroup(group)
	if g == nil {
		return nil
	}
	for _, e := range g.Expressions {
		if e.Op == op {
			return e
		}
	}
	return nil
}

func referencedColumnsIn(refs []ColumnRef, available map[ColumnRef]bool) []ColumnRef {
	seen := make(map[ColumnRef]bool)
	var out []ColumnRef
	for _, ref := range refs {
		for candidate := range available {
			if candidate == ref || (candidate.Column == ref.Column && (ref.Table == "" || candidate.Table == ref.Table)) {
				if !seen[candidate] {
					seen[candidate] = true
					out = append(out, candidate)
				}
			}
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].String() < out[j].String() })
	return out
}

// joinKeys extracts equality key pairs from a join predicate. Keys are ordered
// by the left column name so sorting requirements are deterministic.
func joinKeys(p *Predicate) [][2]ColumnRef {
	if p == nil {
		return nil
	}
	var pairs [][2]ColumnRef
	for _, c := range p.Conjuncts() {
		if c.Kind != PredEq ||
			c.LeftOperand.Kind != OperandColumn ||
			c.RightOperand.Kind != OperandColumn {
			continue
		}
		pairs = append(pairs, [2]ColumnRef{c.LeftOperand.Column, c.RightOperand.Column})
	}
	sort.SliceStable(pairs, func(i, j int) bool {
		a, b := pairs[i][0].String(), pairs[j][0].String()
		if a == b {
			return pairs[i][1].String() < pairs[j][1].String()
		}
		return a < b
	})
	return pairs
}
