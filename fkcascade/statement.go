package fkcascade

import "fmt"

type rootKind int

const (
	rootDelete rootKind = iota
	rootUpdate
	rootInsert
)

type rootOp struct {
	kind    rootKind
	table   string
	id      RowID
	changes map[string]any
	values  map[string]any
}

// Result is the outcome of a successful Statement.Execute.
type Result struct {
	// Applied is the ordered list of mutations actually applied, including
	// root operations and every cascade-derived mutation.
	Applied []PlannedMutation
}

// Statement is an atomic evaluation unit: an ordered list of root mutations
// evaluated together with the full foreign-key cascade closure.
//
// Build a statement with DB.NewStatement, chain Delete/Update/Insert calls,
// then call Evaluate to inspect the computed plan or Execute to apply it
// atomically. The order of root operations is significant for immediate
// RESTRICT checks (operations are applied in submission order).
type Statement struct {
	db    *DB
	roots []rootOp
}

// NewStatement creates an empty statement bound to db.
func (db *DB) NewStatement() *Statement {
	return &Statement{db: db}
}

// Delete stages a root DELETE of row id in table.
func (s *Statement) Delete(table string, id RowID) *Statement {
	s.roots = append(s.roots, rootOp{kind: rootDelete, table: table, id: id})
	return s
}

// Update stages a root UPDATE applying changes (column -> value) to row id.
// The map is copied.
func (s *Statement) Update(table string, id RowID, changes map[string]any) *Statement {
	s.roots = append(s.roots, rootOp{kind: rootUpdate, table: table, id: id, changes: cloneValues(changes)})
	return s
}

// Insert stages a root INSERT and assigns the new RowID immediately. The
// assigned ID can be recovered with LastInsertIDs after staging.
func (s *Statement) Insert(table string, values map[string]any) *Statement {
	id := s.db.allocRowID()
	s.addInsert(table, id, values)
	return s
}

func (s *Statement) addInsert(table string, id RowID, values map[string]any) {
	s.roots = append(s.roots, rootOp{kind: rootInsert, table: table, id: id, values: cloneValues(values)})
}

// LastInsertIDs returns RowIDs assigned to staged Insert operations, in
// staging order.
func (s *Statement) LastInsertIDs() []RowID {
	var ids []RowID
	for _, r := range s.roots {
		if r.kind == rootInsert {
			ids = append(ids, r.id)
		}
	}
	return ids
}

// Len returns the number of staged root operations.
func (s *Statement) Len() int { return len(s.roots) }

// checkRoots validates that every staged root references an existing table
// and (for delete/update) an existing row, and that named columns are known
// when the table declares column metadata.
func (s *Statement) checkRoots() error {
	for i, r := range s.roots {
		t, ok := s.db.schema.Table(r.table)
		if !ok {
			return &NotFoundError{Table: r.table, Kind: "table"}
		}
		ts := s.db.tables[r.table]
		switch r.kind {
		case rootDelete, rootUpdate:
			if _, ok := ts.rows[r.id]; !ok {
				return &NotFoundError{Table: r.table, RowID: r.id, Kind: "row"}
			}
			if r.kind == rootUpdate {
				if err := checkKnownColumns(t, r.changes, i); err != nil {
					return err
				}
			}
		case rootInsert:
			if err := checkKnownColumns(t, r.values, i); err != nil {
				return err
			}
		}
	}
	return nil
}

func checkKnownColumns(t *Table, values map[string]any, rootIndex int) error {
	if len(t.Columns) == 0 {
		return nil
	}
	known := make(map[string]bool, len(t.Columns))
	for _, c := range t.Columns {
		known[c] = true
	}
	for col := range values {
		if !known[col] {
			return fmt.Errorf("%w: root operation #%d on table %q references undeclared column %q",
				ErrInvalidSchema, rootIndex, t.Name, col)
		}
	}
	return nil
}

// Evaluate computes the cascade closure and conflict-checked plan without
// modifying the database. It returns a *ConflictError (or another validation
// error) when the statement cannot be evaluated.
func (s *Statement) Evaluate() (*Plan, error) {
	if len(s.roots) == 0 {
		return &Plan{}, nil
	}
	if err := s.checkRoots(); err != nil {
		return nil, err
	}
	p := newPlanner(s.db.schema, s.db.tables)
	ops, err := p.build(s.roots)
	if err != nil {
		return nil, err
	}
	return planFromOps(ops), nil
}

// Execute evaluates the statement against a snapshot, applies the ordered
// plan with immediate RESTRICT checks, and runs statement-end integrity
// validation (NO ACTION checks and all constraint backstops). Any failure
// restores the snapshot so the statement is atomic.
func (s *Statement) Execute() (*Result, error) {
	if len(s.roots) == 0 {
		return &Result{}, nil
	}
	if err := s.checkRoots(); err != nil {
		return nil, err
	}
	snap := s.db.snapshot()

	// The planner reads the immutable pre-statement snapshot so that graph
	// discovery is a pure function of the starting state plus root demands.
	pl := newPlanner(s.db.schema, snap.tables)
	ops, err := pl.build(s.roots)
	if err != nil {
		// Planning is read-only; nothing was applied.
		return nil, err
	}

	ex := &executor{db: s.db, snap: snap, ops: ops}
	result, err := ex.apply()
	if err != nil {
		s.db.restore(snap)
		return nil, err
	}
	if err := s.db.validateFinal(); err != nil {
		s.db.restore(snap)
		return nil, err
	}
	return result, nil
}

type executor struct {
	db   *DB
	snap *snapshot
	ops  []*planOp
}

// apply mutates the live store in plan order. RESTRICT checks run immediately
// after each parent-side mutation against the current intermediate state.
func (ex *executor) apply() (*Result, error) {
	result := &Result{Applied: make([]PlannedMutation, 0, len(ex.ops))}
	for _, op := range ex.ops {
		rec := PlannedMutation{
			Table: op.table,
			RowID: op.id,
			Kind:  op.kind,
			Paths: append([]string(nil), op.paths...),
			Root:  op.root,
		}
		ts := ex.db.tables[op.table]
		switch op.kind {
		case MutationInsert:
			row := &Row{ID: op.id, Values: cloneValues(op.values)}
			ts.put(row)
			rec.Changes = cloneValues(op.values)
		case MutationDelete:
			ts.remove(op.id)
		case MutationUpdate:
			row := ts.rows[op.id]
			if row == nil {
				return result, &NotFoundError{Table: op.table, RowID: op.id, Kind: "row"}
			}
			if row.Values == nil {
				row.Values = make(map[string]any)
			}
			for col, val := range op.changes {
				row.Values[col] = val
			}
			rec.Changes = cloneValues(op.changes)
		}
		result.Applied = append(result.Applied, rec)

		if err := ex.checkImmediateRestrict(op); err != nil {
			return result, err
		}
	}
	return result, nil
}

// checkImmediateRestrict enforces every RESTRICT edge incident to the mutated
// table at the exact point the triggering parent mutation has been applied.
// It scans the current (partially applied) state, which is what gives
// RESTRICT its immediate, order-sensitive semantics.
func (ex *executor) checkImmediateRestrict(op *planOp) error {
	if op.kind == MutationInsert {
		return nil
	}
	for _, fk := range ex.db.schema.incoming[op.table] {
		var event keyEventKind
		var oldVals []any

		oldRow := ex.snap.tables[op.table].rows[op.id]
		if oldRow == nil {
			continue
		}

		switch op.kind {
		case MutationDelete:
			event = eventDelete
			oldVals = pickColumns(oldRow.Values, fk.RefColumns)
		case MutationUpdate:
			event = eventUpdate
			oldVals = pickColumns(oldRow.Values, fk.RefColumns)
			currentRow := ex.db.tables[op.table].rows[op.id]
			if currentRow == nil {
				continue
			}
			newVals := pickColumns(currentRow.Values, fk.RefColumns)
			if !keyChanged(oldVals, newVals) {
				continue
			}
		}

		if fk.actionForEvent(event) != ActionRestrict {
			continue
		}
		refs := findReferencingRows(fk, oldVals, ex.db.tables)
		if len(refs) > 0 {
			child := refs[0]
			return &RestrictError{
				FKName:      fk.Name,
				Event:       event,
				ParentTable: op.table,
				ParentID:    op.id,
				OldKey:      append([]any(nil), oldVals...),
				ChildTable:  fk.Table,
				ChildID:     child.ID,
				ChildKey:    pickColumns(child.Values, fk.Columns),
			}
		}
	}
	return nil
}
