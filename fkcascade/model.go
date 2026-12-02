package fkcascade

import (
	"fmt"
	"strings"
)

// Action is a foreign-key referential action triggered by a parent-row
// DELETE or UPDATE.
type Action string

const (
	// ActionCascade propagates the parent deletion/key change to child rows.
	ActionCascade Action = "CASCADE"
	// ActionSetNull sets the foreign-key columns of matching child rows to NULL.
	ActionSetNull Action = "SET NULL"
	// ActionSetDefault sets the foreign-key columns of matching child rows to
	// the values supplied in ForeignKey.Defaults.
	ActionSetDefault Action = "SET DEFAULT"
	// ActionRestrict rejects the parent mutation immediately if a referencing
	// row still exists at that point in statement execution.
	ActionRestrict Action = "RESTRICT"
	// ActionNoAction performs the referential check at statement end, allowing
	// coordinated in-statement mutations that restore consistency.
	ActionNoAction Action = "NO ACTION"
)

// MatchMode selects the SQL MATCH semantics for composite foreign keys that
// contain NULL components.
type MatchMode string

const (
	// MatchSimple is the SQL default. Any NULL component in a foreign-key
	// value exempts the row from the referential check; partial NULL keys are
	// allowed.
	MatchSimple MatchMode = "MATCH SIMPLE"
	// MatchFull requires every foreign-key component to be NULL or every
	// component to be non-NULL. A partial NULL composite key is a violation.
	MatchFull MatchMode = "MATCH FULL"
)

// MutationKind identifies the kind of a planned or applied row mutation.
type MutationKind string

const (
	MutationInsert MutationKind = "INSERT"
	MutationUpdate MutationKind = "UPDATE"
	MutationDelete MutationKind = "DELETE"
)

// Table describes a table in the schema. Columns is optional metadata used for
// validation; PrimaryKey names the columns that uniquely identify a row.
// Row identity inside the engine is the internal RowID; PrimaryKey is
// enforced as a uniqueness constraint on the named business columns.
type Table struct {
	Name       string
	Columns    []string
	PrimaryKey []string
}

// ForeignKey describes one directed reference edge from Table (the
// referencing/child table and Columns) to RefTable (the referenced/parent
// table and RefColumns).
//
// Columns and RefColumns must have equal length and are paired by position.
// For ActionSetDefault, Defaults must have the same length as Columns and
// supplies the replacement value for each foreign-key column.
type ForeignKey struct {
	Name       string
	Table      string
	Columns    []string
	RefTable   string
	RefColumns []string
	OnDelete   Action
	OnUpdate   Action
	Match      MatchMode
	Defaults   []any
}

// Schema is the compiled foreign-key graph definition. Use NewDB to validate
// and compile a schema.
type Schema struct {
	Tables []*Table
	FKs    []*ForeignKey

	tables   map[string]*Table
	incoming map[string][]*ForeignKey // RefTable -> edges whose parent is that table
	byName   map[string]*ForeignKey
}

// Table returns the table definition for name.
func (s *Schema) Table(name string) (*Table, bool) {
	t, ok := s.tables[name]
	return t, ok
}

// Incoming returns all foreign-key edges whose referenced (parent) table is
// name, i.e. the edges along which cascade propagation flows when a row of
// name changes.
func (s *Schema) Incoming(name string) []*ForeignKey {
	return s.incoming[name]
}

func normalizeAction(a Action) (Action, error) {
	if a == "" {
		return ActionNoAction, nil
	}
	switch a {
	case ActionCascade, ActionSetNull, ActionSetDefault, ActionRestrict, ActionNoAction:
		return a, nil
	default:
		return "", fmt.Errorf("%w: unknown referential action %q", ErrInvalidSchema, a)
	}
}

func normalizeMatch(m MatchMode) (MatchMode, error) {
	if m == "" {
		return MatchSimple, nil
	}
	switch m {
	case MatchSimple, MatchFull:
		return m, nil
	default:
		return "", fmt.Errorf("%w: unknown MATCH mode %q", ErrInvalidSchema, m)
	}
}

// compileSchema validates the schema and builds the adjacency indexes used by
// the planner and the checker.
func compileSchema(tables []*Table, fks []*ForeignKey) (*Schema, error) {
	if len(tables) == 0 {
		return nil, fmt.Errorf("%w: at least one table is required", ErrInvalidSchema)
	}
	s := &Schema{
		Tables:   tables,
		FKs:      fks,
		tables:   make(map[string]*Table, len(tables)),
		incoming: make(map[string][]*ForeignKey),
		byName:   make(map[string]*ForeignKey, len(fks)),
	}

	for _, t := range tables {
		if t == nil || strings.TrimSpace(t.Name) == "" {
			return nil, fmt.Errorf("%w: table with empty name", ErrInvalidSchema)
		}
		if _, dup := s.tables[t.Name]; dup {
			return nil, fmt.Errorf("%w: duplicate table %q", ErrInvalidSchema, t.Name)
		}
		colSet := make(map[string]bool, len(t.Columns))
		for _, c := range t.Columns {
			if c == "" {
				return nil, fmt.Errorf("%w: table %q has an empty column name", ErrInvalidSchema, t.Name)
			}
			if colSet[c] {
				return nil, fmt.Errorf("%w: table %q declares duplicate column %q", ErrInvalidSchema, t.Name, c)
			}
			colSet[c] = true
		}
		pkSet := make(map[string]bool, len(t.PrimaryKey))
		for _, c := range t.PrimaryKey {
			if c == "" {
				return nil, fmt.Errorf("%w: table %q has an empty primary-key column", ErrInvalidSchema, t.Name)
			}
			if pkSet[c] {
				return nil, fmt.Errorf("%w: table %q has duplicate primary-key column %q", ErrInvalidSchema, t.Name, c)
			}
			pkSet[c] = true
			if len(t.Columns) > 0 && !colSet[c] {
				return nil, fmt.Errorf("%w: table %q primary key column %q is not in Columns", ErrInvalidSchema, t.Name, c)
			}
		}
		s.tables[t.Name] = t
	}

	generated := make(map[string]int)
	for i, fk := range fks {
		if fk == nil {
			return nil, fmt.Errorf("%w: foreign key #%d is nil", ErrInvalidSchema, i)
		}
		if strings.TrimSpace(fk.Table) == "" || strings.TrimSpace(fk.RefTable) == "" {
			return nil, fmt.Errorf("%w: foreign key #%d must name Table and RefTable", ErrInvalidSchema, i)
		}
		child, ok := s.tables[fk.Table]
		if !ok {
			return nil, fmt.Errorf("%w: foreign key %q references unknown child table %q", ErrInvalidSchema, fk.nameOr(i), fk.Table)
		}
		parent, ok := s.tables[fk.RefTable]
		if !ok {
			return nil, fmt.Errorf("%w: foreign key %q references unknown parent table %q", ErrInvalidSchema, fk.nameOr(i), fk.RefTable)
		}
		if len(fk.Columns) == 0 || len(fk.RefColumns) == 0 {
			return nil, fmt.Errorf("%w: foreign key %q must have at least one key column", ErrInvalidSchema, fk.nameOr(i))
		}
		if len(fk.Columns) != len(fk.RefColumns) {
			return nil, fmt.Errorf("%w: foreign key %q has %d child columns but %d referenced columns",
				ErrInvalidSchema, fk.nameOr(i), len(fk.Columns), len(fk.RefColumns))
		}
		if len(fk.Defaults) != 0 && len(fk.Defaults) != len(fk.Columns) {
			return nil, fmt.Errorf("%w: foreign key %q SET DEFAULT needs %d default values, got %d",
				ErrInvalidSchema, fk.nameOr(i), len(fk.Columns), len(fk.Defaults))
		}
		if err := checkColumns(child, fk.Columns, "child"); err != nil {
			return nil, fmt.Errorf("%w: foreign key %q: %v", ErrInvalidSchema, fk.nameOr(i), err)
		}
		if err := checkColumns(parent, fk.RefColumns, "referenced"); err != nil {
			return nil, fmt.Errorf("%w: foreign key %q: %v", ErrInvalidSchema, fk.nameOr(i), err)
		}
		onDelete, err := normalizeAction(fk.OnDelete)
		if err != nil {
			return nil, fmt.Errorf("foreign key %q: %w", fk.nameOr(i), err)
		}
		onUpdate, err := normalizeAction(fk.OnUpdate)
		if err != nil {
			return nil, fmt.Errorf("foreign key %q: %w", fk.nameOr(i), err)
		}
		match, err := normalizeMatch(fk.Match)
		if err != nil {
			return nil, fmt.Errorf("foreign key %q: %w", fk.nameOr(i), err)
		}
		fk.OnDelete = onDelete
		fk.OnUpdate = onUpdate
		fk.Match = match
		if fk.Name == "" {
			base := "fk_" + fk.Table + "_" + strings.Join(fk.Columns, "_")
			generated[base]++
			if generated[base] > 1 {
				fk.Name = fmt.Sprintf("%s_%d", base, generated[base])
			} else {
				fk.Name = base
			}
		}
		if _, dup := s.byName[fk.Name]; dup {
			return nil, fmt.Errorf("%w: duplicate foreign key name %q", ErrInvalidSchema, fk.Name)
		}
		s.byName[fk.Name] = fk
		s.incoming[fk.RefTable] = append(s.incoming[fk.RefTable], fk)
	}
	return s, nil
}

func (fk *ForeignKey) nameOr(i int) string {
	if fk.Name != "" {
		return fk.Name
	}
	return fmt.Sprintf("#%d", i)
}

func checkColumns(t *Table, cols []string, role string) error {
	if len(t.Columns) == 0 {
		return nil // column metadata optional
	}
	known := make(map[string]bool, len(t.Columns))
	for _, c := range t.Columns {
		known[c] = true
	}
	seen := make(map[string]bool, len(cols))
	for _, c := range cols {
		if !known[c] {
			return fmt.Errorf("%s column %q is not declared on table %q", role, c, t.Name)
		}
		if seen[c] {
			return fmt.Errorf("%s key repeats column %q", role, c)
		}
		seen[c] = true
	}
	return nil
}

// actionForEvent returns the action configured for the given parent event.
func (fk *ForeignKey) actionForEvent(event keyEventKind) Action {
	if event == eventDelete {
		return fk.OnDelete
	}
	return fk.OnUpdate
}
