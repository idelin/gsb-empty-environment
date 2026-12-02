package fkcascade

import (
	"errors"
	"fmt"
)

// Sentinel errors usable with errors.Is.
var (
	// ErrInvalidSchema is returned when Schema/Table/ForeignKey definitions are
	// inconsistent.
	ErrInvalidSchema = errors.New("fkcascade: invalid schema")
	// ErrTableNotFound is returned when a statement references an unknown table.
	ErrTableNotFound = errors.New("fkcascade: table not found")
	// ErrRowNotFound is returned when a DELETE/UPDATE targets an unknown RowID.
	ErrRowNotFound = errors.New("fkcascade: row not found")
	// ErrPKViolation is returned when a primary-key uniqueness or NOT NULL rule
	// is violated by the final state of a statement.
	ErrPKViolation = errors.New("fkcascade: primary key violation")
	// ErrFKViolation is the base class for referential-integrity failures,
	// including orphan keys and MATCH FULL partial NULL keys.
	ErrFKViolation = errors.New("fkcascade: foreign key violation")
	// ErrMatchFull marks a MATCH FULL composite key with a partial NULL pattern.
	ErrMatchFull = errors.New("fkcascade: MATCH FULL violation: composite key must be all-NULL or all-NOT NULL")
	// ErrRestrict marks an immediate RESTRICT rejection.
	ErrRestrict = errors.New("fkcascade: RESTRICT violation: referencing row still exists at check time")
	// ErrConflict marks a diamond multi-path conflict where one target row is
	// demanded to undergo incompatible mutations.
	ErrConflict = errors.New("fkcascade: cascade conflict")
)

// NotFoundError describes a missing table or row.
type NotFoundError struct {
	Table string
	RowID RowID
	Kind  string // "table" or "row"
}

func (e *NotFoundError) Error() string {
	if e.Kind == "table" {
		return fmt.Sprintf("%s: table %q", ErrTableNotFound, e.Table)
	}
	return fmt.Sprintf("%s: table %q row %d", ErrRowNotFound, e.Table, e.RowID)
}

func (e *NotFoundError) Unwrap() error {
	if e.Kind == "table" {
		return ErrTableNotFound
	}
	return ErrRowNotFound
}

// ViolationError is a statement-end referential integrity failure (for
// example a NO ACTION check that finds an orphan key).
type ViolationError struct {
	FKName     string
	ChildTable string
	ChildID    RowID
	Columns    []string
	Key        []any
	RefTable   string
	Reason     string
}

func (e *ViolationError) Error() string {
	return fmt.Sprintf("%s: foreign key %q on %s(%s) -> %s: %s (row %d, key=%v)",
		ErrFKViolation, e.FKName, e.ChildTable, joinColNames(e.Columns), e.RefTable, e.Reason, e.ChildID, e.Key)
}

func (e *ViolationError) Unwrap() error { return ErrFKViolation }

// MatchFullError reports a MATCH FULL key with some but not all columns NULL.
type MatchFullError struct {
	FKName     string
	ChildTable string
	ChildID    RowID
	Columns    []string
	Values     []any
}

func (e *MatchFullError) Error() string {
	return fmt.Sprintf("%s: foreign key %q on %s(%s) has partial NULL composite key %v",
		ErrMatchFull, e.FKName, e.ChildTable, joinColNames(e.Columns), e.Values)
}

// Unwrap exposes both the MATCH FULL sentinel and the generic FK sentinel so
// callers can match either class with errors.Is.
func (e *MatchFullError) Unwrap() []error { return []error{ErrMatchFull, ErrFKViolation} }

// RestrictError is raised by an immediate RESTRICT check while applying a
// parent mutation, before the rest of the statement has been applied.
type RestrictError struct {
	FKName      string
	Event       keyEventKind
	ParentTable string
	ParentID    RowID
	OldKey      []any
	ChildTable  string
	ChildID     RowID
	ChildKey    []any
}

func (e *RestrictError) Error() string {
	ev := "DELETE"
	if e.Event == eventUpdate {
		ev = "UPDATE"
	}
	return fmt.Sprintf("%s: foreign key %q RESTRICT %s of %s row %d (old key=%v) still referenced by %s row %d (key=%v)",
		ErrRestrict, e.FKName, ev, e.ParentTable, e.ParentID, e.OldKey, e.ChildTable, e.ChildID, e.ChildKey)
}

func (e *RestrictError) Unwrap() error { return ErrRestrict }

// EventName returns the triggering parent event as "DELETE" or "UPDATE".
func (e *RestrictError) EventName() string {
	if e.Event == eventUpdate {
		return "UPDATE"
	}
	return "DELETE"
}

// ConflictError describes an irreconcilable set of cascade demands converging
// on the same row through different graph paths.
type ConflictError struct {
	Table    string
	RowID    RowID
	Existing []string // human-readable provenance traces already merged
	Incoming string   // trace of the conflicting new demand
	Detail   string
}

func (e *ConflictError) Error() string {
	return fmt.Sprintf("%s on %s row %d: %s\n  existing demands:\n    %s\n  conflicting demand:\n    %s",
		ErrConflict, e.Table, e.RowID, e.Detail, joinTraces(e.Existing), e.Incoming)
}

func (e *ConflictError) Unwrap() error { return ErrConflict }

// PKError reports a primary-key uniqueness or NOT NULL failure.
type PKError struct {
	Table       string
	Columns     []string
	Key         []any
	DuplicateID RowID
	RowID       RowID
	Reason      string
}

func (e *PKError) Error() string {
	return fmt.Sprintf("%s: table %s(%s): %s (key=%v)",
		ErrPKViolation, e.Table, joinColNames(e.Columns), e.Reason, e.Key)
}

func (e *PKError) Unwrap() error { return ErrPKViolation }

func joinColNames(cols []string) string {
	out := ""
	for i, c := range cols {
		if i > 0 {
			out += ", "
		}
		out += c
	}
	return out
}

func joinTraces(traces []string) string {
	out := ""
	for i, t := range traces {
		if i > 0 {
			out += "\n    "
		}
		out += t
	}
	return out
}
