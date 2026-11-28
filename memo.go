package cascades

import (
	"fmt"
	"hash/fnv"
	"math"
	"sort"
	"strings"
)

// Group is a Memo equivalence class.
type Group struct {
	ID          GroupID
	Expressions []*GroupExpression
	Physical    []*PhysicalExpr

	signature         string
	physicalGenerated bool
}

// Signature is the canonical logical fingerprint chosen for the group.
func (g *Group) Signature() string {
	if g == nil {
		return ""
	}
	return g.signature
}

type exprSpec struct {
	Op         LogicalOp
	Table      string
	Predicate  *Predicate
	Columns    []ColumnRef
	GroupBy    []ColumnRef
	Aggregates []AggregateCall
	Children   []GroupID
}

// Memo is a Cascades memo table. It is safe for single-goroutine optimizer
// use; callers that share a Memo must synchronize access.
type Memo struct {
	Catalog *Catalog

	groups  map[GroupID]*Group
	union   map[GroupID]GroupID
	nextID  GroupID
	nextExt ExprID

	bySignature map[string]GroupID
	exprOwner   map[string]GroupID

	stats  map[GroupID]Stats
	root   GroupID
	merges int

	ruleUses map[string]int

	// MaxExplorationSteps is a safety valve for malformed custom catalogs.
	// Normal four-table queries use far fewer steps.
	MaxExplorationSteps int
}

// NewMemo creates an empty memo.
func NewMemo(catalog *Catalog) *Memo {
	if catalog == nil {
		catalog = NewCatalog()
	}
	return &Memo{
		Catalog:             catalog,
		groups:              make(map[GroupID]*Group),
		union:               make(map[GroupID]GroupID),
		nextID:              1,
		nextExt:             1,
		bySignature:         make(map[string]GroupID),
		exprOwner:           make(map[string]GroupID),
		stats:               make(map[GroupID]Stats),
		ruleUses:            make(map[string]int),
		MaxExplorationSteps: 250000,
	}
}

// NewMemoWithCatalog is an explicit alias for NewMemo.
func NewMemoWithCatalog(catalog *Catalog) *Memo { return NewMemo(catalog) }

// Root returns the group of the most recently inserted logical expression.
func (m *Memo) Root() GroupID { return m.Find(m.root) }

// Find returns the canonical group id after any merges.
func (m *Memo) Find(id GroupID) GroupID {
	if m == nil {
		return 0
	}
	if _, ok := m.groups[id]; ok {
		if next, ok := m.union[id]; ok && next != id {
			return m.Find(next)
		}
		return id
	}
	if next, ok := m.union[id]; ok && next != id {
		return m.Find(next)
	}
	return id
}

func (m *Memo) canonicalGroup(id GroupID) *Group {
	return m.groups[m.Find(id)]
}

// Group returns a group after resolving merge aliases.
func (m *Memo) Group(id GroupID) *Group { return m.canonicalGroup(id) }

// Groups returns all live groups in deterministic id order.
func (m *Memo) Groups() []*Group {
	out := make([]*Group, 0, len(m.groups))
	for _, g := range m.groups {
		out = append(out, g)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ID < out[j].ID })
	return out
}

// Insert logicalizes and inserts a tree, recursively reusing structurally
// identical subtrees. It returns the root equivalence class.
func (m *Memo) Insert(expr *LogicalExpr) GroupID {
	if m == nil || expr == nil {
		return 0
	}
	m.ensure()
	g := m.insertTree(expr)
	m.root = g
	return g
}

// InsertLogical is an alias for Insert.
func (m *Memo) InsertLogical(expr *LogicalExpr) GroupID { return m.Insert(expr) }

func (m *Memo) ensure() {
	if m.Catalog == nil {
		m.Catalog = NewCatalog()
	}
	if m.groups == nil {
		m.groups = make(map[GroupID]*Group)
	}
	if m.union == nil {
		m.union = make(map[GroupID]GroupID)
	}
	if m.nextID == 0 {
		m.nextID = 1
	}
	if m.nextExt == 0 {
		m.nextExt = 1
	}
	if m.bySignature == nil {
		m.bySignature = make(map[string]GroupID)
	}
	if m.exprOwner == nil {
		m.exprOwner = make(map[string]GroupID)
	}
	if m.stats == nil {
		m.stats = make(map[GroupID]Stats)
	}
	if m.ruleUses == nil {
		m.ruleUses = make(map[string]int)
	}
	if m.MaxExplorationSteps == 0 {
		m.MaxExplorationSteps = 250000
	}
}

func (m *Memo) insertTree(expr *LogicalExpr) GroupID {
	children := make([]GroupID, len(expr.Children))
	for i, child := range expr.Children {
		if child == nil {
			continue
		}
		children[i] = m.insertTree(child)
	}
	spec := exprSpec{
		Op:         expr.Op,
		Table:      expr.Table,
		Predicate:  expr.Predicate,
		Columns:    append([]ColumnRef(nil), expr.Columns...),
		GroupBy:    append([]ColumnRef(nil), expr.GroupBy...),
		Aggregates: append([]AggregateCall(nil), expr.Aggregates...),
		Children:   children,
	}
	return m.ensureGroup(spec)
}

func (m *Memo) ensureGroup(spec exprSpec) GroupID {
	canonicalizeChildren(&spec, m.Find)
	key := m.globalKey(spec)
	if gid, ok := m.exprOwner[key]; ok {
		if group := m.canonicalGroup(gid); group != nil {
			return group.ID
		}
		delete(m.exprOwner, key)
	}
	if gid, ok := m.bySignature[key]; ok {
		if group := m.canonicalGroup(gid); group != nil {
			return group.ID
		}
		delete(m.bySignature, key)
	}
	gid := m.nextID
	m.nextID++
	g := &Group{ID: gid, signature: key}
	m.groups[gid] = g
	m.bySignature[key] = gid
	e := m.appendExpression(g, spec)
	if e == nil {
		// This can only be caused by a malformed self-referential input.
		delete(m.groups, gid)
		delete(m.bySignature, key)
		return 0
	}
	m.exprOwner[key] = gid
	return gid
}

func canonicalizeChildren(spec *exprSpec, find func(GroupID) GroupID) {
	for i := range spec.Children {
		spec.Children[i] = find(spec.Children[i])
	}
}

// AddExpression adds a logical expression to an existing equivalence class.
// The children are canonicalized through merge aliases before deduplication.
func (m *Memo) AddExpression(group GroupID, expr *LogicalExpr) (*GroupExpression, error) {
	if m == nil || expr == nil {
		return nil, fmt.Errorf("cascades: nil expression")
	}
	m.ensure()
	gid := m.Find(group)
	if m.groups[gid] == nil {
		return nil, fmt.Errorf("cascades: unknown group %d", group)
	}
	children := make([]GroupID, len(expr.Children))
	for i, child := range expr.Children {
		if child == nil {
			return nil, fmt.Errorf("cascades: nil child %d", i)
		}
		childGroup := m.insertTree(child)
		children[i] = childGroup
	}
	spec := exprSpec{
		Op:         expr.Op,
		Table:      expr.Table,
		Predicate:  expr.Predicate,
		Columns:    append([]ColumnRef(nil), expr.Columns...),
		GroupBy:    append([]ColumnRef(nil), expr.GroupBy...),
		Aggregates: append([]AggregateCall(nil), expr.Aggregates...),
		Children:   children,
	}
	e := m.addSpec(gid, spec)
	if e == nil {
		return nil, fmt.Errorf("cascades: expression cannot be added to group %d", group)
	}
	return e, nil
}

func (m *Memo) addSpec(gid GroupID, spec exprSpec) *GroupExpression {
	gid = m.Find(gid)
	g := m.groups[gid]
	if g == nil {
		return nil
	}
	canonicalizeChildren(&spec, m.Find)
	for _, child := range spec.Children {
		if m.Find(child) == gid {
			return nil
		}
	}
	local := m.localKey(spec)
	for _, existing := range g.Expressions {
		if m.localKeyExpr(existing) == local {
			return existing
		}
	}
	e := m.appendExpression(g, spec)
	if e == nil {
		return nil
	}
	global := m.globalKey(spec)
	if owner, ok := m.exprOwner[global]; ok {
		owner = m.Find(owner)
		if owner != gid {
			merged := m.MergeGroups(gid, owner)
			if mg := m.groups[merged]; mg != nil {
				for _, candidate := range mg.Expressions {
					if m.localKeyExpr(candidate) == local {
						return candidate
					}
				}
			}
		}
	}
	m.exprOwner[global] = gid
	if _, ok := m.bySignature[global]; !ok {
		m.bySignature[global] = gid
	}
	return e
}

func (m *Memo) appendExpression(g *Group, spec exprSpec) *GroupExpression {
	if g == nil {
		return nil
	}
	e := &GroupExpression{
		ID:         m.nextExt,
		Group:      g.ID,
		Op:         spec.Op,
		Table:      spec.Table,
		Predicate:  spec.Predicate,
		Columns:    append([]ColumnRef(nil), spec.Columns...),
		GroupBy:    append([]ColumnRef(nil), spec.GroupBy...),
		Aggregates: append([]AggregateCall(nil), spec.Aggregates...),
		Children:   append([]GroupID(nil), spec.Children...),
		applied:    make(map[string]bool),
	}
	m.nextExt++
	g.Expressions = append(g.Expressions, e)
	g.Physical = nil
	g.physicalGenerated = false
	if len(g.Expressions) == 1 {
		delete(m.stats, g.ID)
	}
	return e
}

func (m *Memo) localKey(spec exprSpec) string {
	return m.specKey(spec, func(g GroupID) string { return fmt.Sprintf("%d", m.Find(g)) })
}

func (m *Memo) localKeyExpr(e *GroupExpression) string {
	return m.localKey(m.specOf(e))
}

func (m *Memo) globalKey(spec exprSpec) string {
	full := m.specKey(spec, func(g GroupID) string {
		fg := m.Find(g)
		if grp := m.groups[fg]; grp != nil {
			return grp.signature
		}
		return fmt.Sprintf("g%d", fg)
	})
	h := fnv.New64a()
	_, _ = h.Write([]byte(full))
	return fmt.Sprintf("sig:%016x", h.Sum64())
}

func (m *Memo) globalKeyExpr(e *GroupExpression) string {
	return m.globalKey(m.specOf(e))
}

func (m *Memo) specOf(e *GroupExpression) exprSpec {
	return exprSpec{
		Op:         e.Op,
		Table:      e.Table,
		Predicate:  e.Predicate,
		Columns:    e.Columns,
		GroupBy:    e.GroupBy,
		Aggregates: e.Aggregates,
		Children:   e.Children,
	}
}

func (m *Memo) specKey(spec exprSpec, child func(GroupID) string) string {
	var b strings.Builder
	fmt.Fprintf(&b, "%d|%s|", int(spec.Op), spec.Table)
	if spec.Predicate != nil {
		b.WriteString(spec.Predicate.canonical())
	}
	b.WriteString("|cols:")
	for _, c := range spec.Columns {
		b.WriteString(c.String())
		b.WriteByte(',')
	}
	b.WriteString("|group:")
	// Group-by order is semantically irrelevant, but it is the physical
	// ordering advertised by StreamAgg, so it remains part of the logical
	// fingerprint to avoid discarding a directly useful order alternative.
	for _, c := range spec.GroupBy {
		b.WriteString(c.String())
		b.WriteByte(',')
	}
	b.WriteString("|aggs:")
	aggs := append([]AggregateCall(nil), spec.Aggregates...)
	sort.Slice(aggs, func(i, j int) bool { return aggs[i].String() < aggs[j].String() })
	for _, a := range aggs {
		b.WriteString(a.String())
		b.WriteByte(',')
	}
	b.WriteString("|kids:")
	for _, id := range spec.Children {
		b.WriteString(child(id))
		b.WriteByte(',')
	}
	return b.String()
}

// Fingerprint returns a stable 64-bit hash of the logical expression. Child
// identities are group ids, so fingerprints are suitable for Memo dedup.
func (m *Memo) Fingerprint(e *GroupExpression) uint64 {
	if e == nil {
		return 0
	}
	h := fnv.New64a()
	_, _ = h.Write([]byte(m.localKeyExpr(e)))
	return h.Sum64()
}

// Fingerprint returns a stable 64-bit hash for the group expression's local
// logical identity.
func (e *GroupExpression) Fingerprint() uint64 {
	if e == nil {
		return 0
	}
	h := fnv.New64a()
	parts := []string{e.Op.String(), e.Table}
	if e.Predicate != nil {
		parts = append(parts, e.Predicate.canonical())
	}
	for _, c := range e.Columns {
		parts = append(parts, "c:"+c.String())
	}
	for _, c := range e.GroupBy {
		parts = append(parts, "g:"+c.String())
	}
	for _, a := range e.Aggregates {
		parts = append(parts, "a:"+a.String())
	}
	for _, child := range e.Children {
		parts = append(parts, fmt.Sprintf("k:%d", child))
	}
	_, _ = h.Write([]byte(strings.Join(parts, "|")))
	return h.Sum64()
}

// MergeGroups merges two equivalence classes and returns the surviving id.
// Every parent expression referring to either class is rewritten to the
// survivor and all affected groups are deduplicated. Merges caused by newly
// discovered structural duplicates are applied transitively.
func (m *Memo) MergeGroups(a, b GroupID) GroupID {
	if m == nil {
		return 0
	}
	m.ensure()
	a, b = m.Find(a), m.Find(b)
	if a == 0 || b == 0 {
		return 0
	}
	if m.groups[a] == nil || m.groups[b] == nil || a == b {
		return a
	}
	m.merges++
	pending := [][2]GroupID{{a, b}}
	for len(pending) != 0 {
		pair := pending[len(pending)-1]
		pending = pending[:len(pending)-1]
		target, loser := m.Find(pair[0]), m.Find(pair[1])
		if loser == 0 || loser == target || m.groups[loser] == nil {
			continue
		}
		if loser < target {
			target, loser = loser, target
		}
		tg, lg := m.groups[target], m.groups[loser]
		if tg == nil || lg == nil {
			continue
		}

		m.union[loser] = target
		tg.Expressions = append(tg.Expressions, lg.Expressions...)
		delete(m.groups, loser)
		tg.Physical = nil
		tg.physicalGenerated = false

		for _, g := range m.groups {
			for i := len(g.Expressions) - 1; i >= 0; i-- {
				e := g.Expressions[i]
				for j, child := range e.Children {
					e.Children[j] = m.Find(child)
				}
				e.Group = g.ID
				if containsGroup(e.Children, g.ID) {
					g.Expressions = append(g.Expressions[:i], g.Expressions[i+1:]...)
				}
			}
			m.dedupeGroup(g)
		}
		m.stats = make(map[GroupID]Stats)
		for _, g := range m.groups {
			g.Physical = nil
			g.physicalGenerated = false
		}

		collisions := m.rebuildMetadata()
		for _, pair := range collisions {
			pending = append(pending, pair)
		}
	}
	return m.Find(a)
}

func containsGroup(ids []GroupID, id GroupID) bool {
	for _, x := range ids {
		if x == id {
			return true
		}
	}
	return false
}

func (m *Memo) dedupeGroup(g *Group) {
	if g == nil || len(g.Expressions) < 2 {
		return
	}
	seen := make(map[string]*GroupExpression, len(g.Expressions))
	out := g.Expressions[:0]
	for _, e := range g.Expressions {
		key := m.localKeyExpr(e)
		if prior, ok := seen[key]; ok {
			for rule := range e.applied {
				prior.applied[rule] = true
			}
			continue
		}
		seen[key] = e
		out = append(out, e)
	}
	g.Expressions = out
}

// rebuildMetadata reconstructs signature/owner indexes and returns pairs of
// groups that must be merged because they own the same expression.
func (m *Memo) rebuildMetadata() [][2]GroupID {
	m.bySignature = make(map[string]GroupID)
	m.exprOwner = make(map[string]GroupID)
	var collisions [][2]GroupID
	groups := m.Groups()

	for _, g := range groups {
		if len(g.Expressions) == 0 {
			continue
		}
		signature := ""
		for _, e := range g.Expressions {
			key := m.globalKeyExpr(e)
			if signature == "" || key < signature {
				signature = key
			}
			if owner, ok := m.exprOwner[key]; ok {
				if owner != g.ID {
					collisions = append(collisions, [2]GroupID{g.ID, owner})
				}
			} else {
				m.exprOwner[key] = g.ID
			}
		}
		g.signature = signature
		if owner, ok := m.bySignature[signature]; ok && owner != g.ID {
			collisions = append(collisions, [2]GroupID{g.ID, owner})
		} else {
			m.bySignature[signature] = g.ID
		}
	}
	return collisions
}

// Merges returns the number of group merges performed.
func (m *Memo) Merges() int { return m.merges }

// MergeCount is an alias for Merges.
func (m *Memo) MergeCount() int { return m.merges }

// ExpressionCount returns the number of logical expressions in a group.
func (m *Memo) ExpressionCount(group GroupID) int {
	g := m.canonicalGroup(group)
	if g == nil {
		return 0
	}
	return len(g.Expressions)
}

// RuleApplications returns aggregate rule invocation counts by rule name.
func (m *Memo) RuleApplications() map[string]int {
	out := make(map[string]int, len(m.ruleUses))
	for k, v := range m.ruleUses {
		out[k] = v
	}
	return out
}

func (m *Memo) noteRule(name string) {
	m.ruleUses[name]++
}

// SetTableStats updates a table entry and invalidates cardinality estimates.
func (m *Memo) SetTableStats(t *TableStats) {
	m.ensure()
	m.Catalog.AddTable(t)
	m.stats = make(map[GroupID]Stats)
	for _, g := range m.groups {
		g.Physical = nil
		g.physicalGenerated = false
	}
}

// GroupStats computes and caches cardinality/column estimates for a group.
func (m *Memo) GroupStats(group GroupID) Stats {
	m.ensure()
	visiting := make(map[GroupID]bool)
	return m.groupStats(group, visiting)
}

// Stats is an alias for GroupStats.
func (m *Memo) Stats(group GroupID) Stats { return m.GroupStats(group) }

// Cardinality returns the estimated output rows of a group.
func (m *Memo) Cardinality(group GroupID) float64 {
	return m.GroupStats(group).Rows
}

// EstimatedRows is an alias for Cardinality.
func (m *Memo) EstimatedRows(group GroupID) float64 { return m.Cardinality(group) }

// FilterSelectivity estimates a predicate against the output of a group.
func (m *Memo) FilterSelectivity(group GroupID, predicate *Predicate) float64 {
	return estimateSelectivity(predicate, m.GroupStats(group))
}

func (m *Memo) groupStats(group GroupID, visiting map[GroupID]bool) Stats {
	gid := m.Find(group)
	if v, ok := m.stats[gid]; ok {
		return v
	}
	g := m.groups[gid]
	if g == nil || len(g.Expressions) == 0 || visiting[gid] {
		return Stats{Rows: 0, Columns: map[ColumnRef]ColumnStats{}}
	}
	visiting[gid] = true
	s := m.estimateExpr(g.Expressions[0], visiting)
	delete(visiting, gid)
	m.stats[gid] = s
	return s
}

func (m *Memo) estimateExpr(e *GroupExpression, visiting map[GroupID]bool) Stats {
	if e == nil {
		return Stats{Columns: map[ColumnRef]ColumnStats{}}
	}
	switch e.Op {
	case LogicalScan:
		return m.scanStats(e.Table)
	case LogicalFilter:
		child := m.childStats(e, 0, visiting)
		return Stats{Rows: child.Rows * estimateSelectivity(e.Predicate, child), Columns: child.Columns}
	case LogicalProject:
		child := m.childStats(e, 0, visiting)
		out := Stats{Rows: child.Rows, Columns: make(map[ColumnRef]ColumnStats)}
		for _, c := range e.Columns {
			if cs, ok := child.Column(c); ok {
				out.Columns[normalizeOutputColumn(c, e, child)] = cs
			} else {
				out.Columns[c] = defaultColumnStats()
			}
		}
		if len(e.Columns) == 0 {
			out.Columns = child.Columns
		}
		return out
	case LogicalInnerJoin:
		left := m.childStats(e, 0, visiting)
		right := m.childStats(e, 1, visiting)
		cols := make(map[ColumnRef]ColumnStats, len(left.Columns)+len(right.Columns))
		for c, v := range left.Columns {
			cols[c] = v
		}
		for c, v := range right.Columns {
			cols[c] = v
		}
		combined := Stats{Columns: cols}
		sel := estimateSelectivity(e.Predicate, combined)
		rows := left.Rows * right.Rows * sel
		if left.Rows == 0 || right.Rows == 0 {
			rows = 0
		}
		// Equality joins cap the output by the referential relationship.
		if e.Predicate != nil {
			for _, p := range e.Predicate.Conjuncts() {
				if p.Kind == PredEq && p.LeftOperand.Kind == OperandColumn && p.RightOperand.Kind == OperandColumn {
					if cs, ok := combined.Column(p.LeftOperand.Column); ok && cs.Distinct > 0 {
						rows = math.Min(rows, math.Max(left.Rows, right.Rows)*1.25)
					}
				}
			}
		}
		if rows < 1 && left.Rows > 0 && right.Rows > 0 {
			rows = 1
		}
		return Stats{Rows: rows, Columns: cols}
	case LogicalAggregate:
		child := m.childStats(e, 0, visiting)
		distinct := 1.0
		if len(e.GroupBy) != 0 {
			for _, c := range e.GroupBy {
				cs, ok := child.Column(c)
				if !ok || cs.Distinct <= 0 {
					cs = defaultColumnStats()
				}
				distinct *= cs.Distinct
			}
		}
		rows := 1.0
		if len(e.GroupBy) != 0 {
			rows = math.Min(child.Rows, distinct)
			if child.Rows == 0 {
				rows = 0
			}
		}
		cols := make(map[ColumnRef]ColumnStats, len(e.GroupBy)+len(e.Aggregates))
		for _, c := range e.GroupBy {
			cs, ok := child.Column(c)
			if !ok {
				cs = defaultColumnStats()
			}
			cols[normalizeOutputColumn(c, e, child)] = cs
		}
		for _, a := range e.Aggregates {
			alias := a.Alias
			if alias.Column == "" && alias.Table == "" {
				alias = ColumnRef{Column: a.Function + "_" + a.Column.Column}
			}
			cols[alias] = ColumnStats{Distinct: math.Max(1, rows)}
		}
		return Stats{Rows: rows, Columns: cols}
	default:
		return Stats{Columns: map[ColumnRef]ColumnStats{}}
	}
}

func (m *Memo) childStats(e *GroupExpression, index int, visiting map[GroupID]bool) Stats {
	if e == nil || index < 0 || index >= len(e.Children) {
		return Stats{Rows: 0, Columns: map[ColumnRef]ColumnStats{}}
	}
	return m.groupStats(e.Children[index], visiting)
}

func normalizeOutputColumn(c ColumnRef, e *GroupExpression, child Stats) ColumnRef {
	if c.Table != "" {
		return c
	}
	var best ColumnRef
	found := false
	for ref := range child.Columns {
		if ref.Column == c.Column {
			if !found || ref.String() < best.String() {
				best = ref
				found = true
			}
		}
	}
	if found {
		return best
	}
	return c
}

func (m *Memo) scanStats(table string) Stats {
	t := m.Catalog.Table(table)
	rows := 1000.0
	cols := make(map[ColumnRef]ColumnStats)
	if t != nil {
		rows = math.Max(0, t.Rows)
		for name, cs := range t.Columns {
			if cs.Distinct <= 0 {
				cs = defaultColumnStats()
			}
			cols[ColumnRef{Table: table, Column: name}] = cs
		}
	}
	return Stats{Rows: rows, Columns: cols}
}

// Columns returns the group's visible columns in deterministic order.
func (m *Memo) Columns(group GroupID) []ColumnRef {
	s := m.GroupStats(group)
	out := make([]ColumnRef, 0, len(s.Columns))
	for c := range s.Columns {
		out = append(out, c)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].String() < out[j].String() })
	return out
}

func (m *Memo) columnSet(group GroupID) map[ColumnRef]bool {
	out := make(map[ColumnRef]bool)
	for c := range m.GroupStats(group).Columns {
		out[c] = true
	}
	return out
}

func (m *Memo) groupTables(group GroupID) map[string]bool {
	out := make(map[string]bool)
	for c := range m.GroupStats(group).Columns {
		if c.Table != "" {
			out[c.Table] = true
		}
	}
	// A scan group is authoritative even when statistics are absent.
	g := m.canonicalGroup(group)
	if g != nil {
		for _, e := range g.Expressions {
			if e.Op == LogicalScan && e.Table != "" {
				out[e.Table] = true
			}
		}
	}
	return out
}

// Validate performs inexpensive structural checks useful in tests and
// integration code. It detects dangling references and direct self cycles.
func (m *Memo) Validate() error {
	m.ensure()
	for id, g := range m.groups {
		if m.Find(id) != id {
			continue
		}
		seen := make(map[string]bool)
		for _, e := range g.Expressions {
			key := m.localKeyExpr(e)
			if seen[key] {
				return fmt.Errorf("cascades: duplicate expression in group %d", id)
			}
			seen[key] = true
			if e.Group != id {
				return fmt.Errorf("cascades: expression %d has stale group %d, want %d", e.ID, e.Group, id)
			}
			for _, child := range e.Children {
				fc := m.Find(child)
				if fc == id {
					return fmt.Errorf("cascades: group %d contains a direct self cycle", id)
				}
				if m.groups[fc] == nil {
					return fmt.Errorf("cascades: group %d references missing group %d", id, child)
				}
			}
		}
	}
	state := make(map[GroupID]uint8)
	var visit func(GroupID) error
	visit = func(id GroupID) error {
		id = m.Find(id)
		switch state[id] {
		case 1:
			return fmt.Errorf("cascades: group cycle through group %d", id)
		case 2:
			return nil
		}
		state[id] = 1
		g := m.groups[id]
		if g != nil {
			for _, e := range g.Expressions {
				for _, child := range e.Children {
					if err := visit(child); err != nil {
						return err
					}
				}
			}
		}
		state[id] = 2
		return nil
	}
	for _, g := range m.Groups() {
		if err := visit(g.ID); err != nil {
			return err
		}
	}
	return nil
}
