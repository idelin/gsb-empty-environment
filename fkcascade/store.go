package fkcascade

import (
	"fmt"
)

// Row is one stored row. Values maps column name to cell value; a nil value
// means SQL NULL. ID is the engine-local row identity.
type Row struct {
	ID     RowID
	Values map[string]any
}

func (r *Row) clone() *Row {
	return &Row{ID: r.ID, Values: cloneValues(r.Values)}
}

type tableStore struct {
	rows  map[RowID]*Row
	order []RowID // insertion order; stale IDs may remain after deletes and are skipped
}

func newTableStore() *tableStore {
	return &tableStore{rows: make(map[RowID]*Row)}
}

func (ts *tableStore) put(r *Row) {
	if _, exists := ts.rows[r.ID]; !exists {
		ts.order = append(ts.order, r.ID)
	}
	ts.rows[r.ID] = r
}

func (ts *tableStore) remove(id RowID) {
	delete(ts.rows, id)
}

func (ts *tableStore) clone() *tableStore {
	cp := &tableStore{rows: make(map[RowID]*Row, len(ts.rows)), order: append([]RowID(nil), ts.order...)}
	for id, r := range ts.rows {
		cp.rows[id] = r.clone()
	}
	return cp
}

// snapshot is a deep copy of all stored state used for atomic rollback.
type snapshot struct {
	nextRowID RowID
	tables    map[string]*tableStore
}

// DB is the in-memory database execution state bound to a compiled Schema.
// It is safe for sequential use; the package does not provide concurrency
// control around a single DB.
type DB struct {
	schema    *Schema
	tables    map[string]*tableStore
	nextRowID RowID
}

// NewDB validates schema and returns an empty database bound to it.
func NewDB(schema *Schema) (*DB, error) {
	if schema == nil {
		return nil, fmt.Errorf("%w: nil schema", ErrInvalidSchema)
	}
	// schema is expected to come from CompileSchema; tolerate a hand-built
	// Schema by compiling its public fields once.
	if schema.tables == nil {
		compiled, err := compileSchema(schema.Tables, schema.FKs)
		if err != nil {
			return nil, err
		}
		schema = compiled
	}
	db := &DB{
		schema: schema,
		tables: make(map[string]*tableStore, len(schema.Tables)),
	}
	for _, t := range schema.Tables {
		db.tables[t.Name] = newTableStore()
	}
	return db, nil
}

// CompileSchema validates a schema definition and returns the compiled graph.
func CompileSchema(tables []*Table, fks []*ForeignKey) (*Schema, error) {
	return compileSchema(tables, fks)
}

// Schema returns the compiled schema.
func (db *DB) Schema() *Schema { return db.schema }

func (db *DB) allocRowID() RowID {
	db.nextRowID++
	return db.nextRowID
}

func (db *DB) snapshot() *snapshot {
	snap := &snapshot{nextRowID: db.nextRowID, tables: make(map[string]*tableStore, len(db.tables))}
	for name, ts := range db.tables {
		snap.tables[name] = ts.clone()
	}
	return snap
}

func (db *DB) restore(snap *snapshot) {
	db.nextRowID = snap.nextRowID
	db.tables = snap.tables
}

func (db *DB) tableStore(name string) (*tableStore, error) {
	ts, ok := db.tables[name]
	if !ok {
		return nil, &NotFoundError{Table: name, Kind: "table"}
	}
	return ts, nil
}

// Row returns the row with the given engine RowID.
func (db *DB) Row(table string, id RowID) (*Row, bool) {
	ts, ok := db.tables[table]
	if !ok {
		return nil, false
	}
	r, ok := ts.rows[id]
	return r, ok
}

// Rows returns all live rows of table in insertion order.
func (db *DB) Rows(table string) []*Row {
	ts, ok := db.tables[table]
	if !ok {
		return nil
	}
	out := make([]*Row, 0, len(ts.rows))
	for _, id := range ts.order {
		if r, ok := ts.rows[id]; ok {
			out = append(out, r)
		}
	}
	return out
}

// Count returns the number of live rows in table.
func (db *DB) Count(table string) int {
	ts, ok := db.tables[table]
	if !ok {
		return 0
	}
	return len(ts.rows)
}

// CheckIntegrity runs the same primary-key and foreign-key validation used at
// the end of every statement against the current state. It is useful for
// fixtures and tests that load data through low-level means.
func (db *DB) CheckIntegrity() error {
	return db.validateFinal()
}

// TableNames returns schema table names in declaration order.
func (db *DB) TableNames() []string {
	out := make([]string, 0, len(db.schema.Tables))
	for _, t := range db.schema.Tables {
		out = append(out, t.Name)
	}
	return out
}

// Insert inserts one row and validates primary-key and foreign-key
// constraints as a single-statement unit. It returns the assigned RowID.
func (db *DB) Insert(table string, values map[string]any) (RowID, error) {
	s := db.NewStatement()
	id := db.allocRowID()
	s.addInsert(table, id, values)
	if _, err := s.Execute(); err != nil {
		return 0, err
	}
	return id, nil
}

// Delete removes a single row via a one-root statement, running the full
// cascade evaluation and statement-end checks.
func (db *DB) Delete(table string, id RowID) error {
	s := db.NewStatement()
	s.Delete(table, id)
	_, err := s.Execute()
	return err
}

// Update applies a partial column update to a single row via a one-root
// statement, running cascade evaluation for any referenced key changes.
func (db *DB) Update(table string, id RowID, changes map[string]any) error {
	s := db.NewStatement()
	s.Update(table, id, changes)
	_, err := s.Execute()
	return err
}

// validateFinal checks every primary-key uniqueness rule and every foreign
// key constraint (with MATCH semantics) against the current state. It is the
// statement-end check point for NO ACTION constraints and the backstop for
// all constraints after a statement's mutations have been applied.
func (db *DB) validateFinal() error {
	for _, t := range db.schema.Tables {
		ts := db.tables[t.Name]
		if len(t.PrimaryKey) > 0 {
			seen := make(map[string]RowID)
			for _, id := range ts.order {
				r, ok := ts.rows[id]
				if !ok {
					continue
				}
				keyVals := pickColumns(r.Values, t.PrimaryKey)
				if n := countNulls(keyVals); n > 0 {
					return &PKError{
						Table: t.Name, Columns: append([]string(nil), t.PrimaryKey...),
						Key: keyVals, RowID: id, Reason: "primary key columns must be NOT NULL",
					}
				}
				key := canonicalKey(keyVals)
				if prev, dup := seen[key]; dup {
					return &PKError{
						Table: t.Name, Columns: append([]string(nil), t.PrimaryKey...),
						Key: keyVals, DuplicateID: prev, RowID: id,
						Reason: fmt.Sprintf("duplicate primary key (existing row %d)", prev),
					}
				}
				seen[key] = id
			}
		}
	}

	for _, fk := range db.schema.FKs {
		childTS := db.tables[fk.Table]
		for _, id := range childTS.order {
			r, ok := childTS.rows[id]
			if !ok {
				continue
			}
			if err := checkRowForeignKey(fk, r, db.tables); err != nil {
				return err
			}
		}
	}
	return nil
}

// checkRowForeignKey validates one child row against one foreign key using the
// configured MATCH semantics and parent existence.
func checkRowForeignKey(fk *ForeignKey, row *Row, tables map[string]*tableStore) error {
	fkVals := pickColumns(row.Values, fk.Columns)
	nullCount := countNulls(fkVals)
	switch fk.Match {
	case MatchFull:
		if nullCount == len(fkVals) {
			return nil // all-NULL key is allowed without a parent match
		}
		if nullCount > 0 {
			return &MatchFullError{
				FKName: fk.Name, ChildTable: fk.Table, ChildID: row.ID,
				Columns: append([]string(nil), fk.Columns...), Values: fkVals,
			}
		}
	default: // MATCH SIMPLE
		if nullCount > 0 {
			return nil // any NULL component exempts the row from the check
		}
	}

	parentTS := tables[fk.RefTable]
	if parentTS == nil {
		return &ViolationError{
			FKName: fk.Name, ChildTable: fk.Table, ChildID: row.ID,
			Columns: append([]string(nil), fk.Columns...), Key: fkVals,
			RefTable: fk.RefTable, Reason: "referenced table is missing",
		}
	}
	for _, pid := range parentTS.order {
		parent, ok := parentTS.rows[pid]
		if !ok {
			continue
		}
		refVals := pickColumns(parent.Values, fk.RefColumns)
		if keyMatch(fkVals, refVals) {
			return nil
		}
	}
	return &ViolationError{
		FKName: fk.Name, ChildTable: fk.Table, ChildID: row.ID,
		Columns: append([]string(nil), fk.Columns...), Key: fkVals,
		RefTable: fk.RefTable,
		Reason:   "no referenced parent row matches the foreign key",
	}
}

// findReferencingRows returns live rows of the child table whose foreign-key
// columns match keyVals with equality join semantics. It is used by immediate
// RESTRICT checks against the intermediate application state.
func findReferencingRows(fk *ForeignKey, keyVals []any, tables map[string]*tableStore) []*Row {
	ts := tables[fk.Table]
	if ts == nil {
		return nil
	}
	var out []*Row
	for _, id := range ts.order {
		r, ok := ts.rows[id]
		if !ok {
			continue
		}
		if keyMatch(pickColumns(r.Values, fk.Columns), keyVals) {
			out = append(out, r)
		}
	}
	return out
}
