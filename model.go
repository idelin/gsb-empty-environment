package indexsplit

import (
	"fmt"
	"sort"
)

// Table is a logical base table: row ID to current row.
type Table map[string]Row

// CandidateTable is one concrete initial table supplied to the equivalence
// check.
type CandidateTable struct {
	Name string
	Rows Table
}

// NullPolicy controls equality of NULL key components in the unique index.
type NullPolicy uint8

const (
	// NullsDistinct lets rows containing NULL key components coexist.
	NullsDistinct NullPolicy = iota
	// NullsNotDistinct treats NULL key components as equal.
	NullsNotDistinct
)

// IndexConfig describes the secondary partial unique index.
type IndexConfig struct {
	Name       string
	KeyColumns []string
	Predicate  Predicate
	NullPolicy NullPolicy
}

// Entry is one committed or tentative index entry.
type Entry struct {
	Key   []Value
	RowID string
}

func (e Entry) clone() Entry {
	return Entry{Key: cloneValues(e.Key), RowID: e.RowID}
}

// IndexSnapshot is a deterministic set of index entries.
type IndexSnapshot struct {
	Entries []Entry
}

func cloneSnapshot(in IndexSnapshot) IndexSnapshot {
	if in.Entries == nil {
		return IndexSnapshot{}
	}
	out := make([]Entry, len(in.Entries))
	for i, entry := range in.Entries {
		out[i] = entry.clone()
	}
	return IndexSnapshot{Entries: out}
}

func (s IndexSnapshot) Equal(other IndexSnapshot) bool {
	if len(s.Entries) != len(other.Entries) {
		return false
	}
	counts := make(map[string]int, len(s.Entries))
	for _, entry := range s.Entries {
		counts[entryIdentity(entry)]++
	}
	for _, entry := range other.Entries {
		identity := entryIdentity(entry)
		counts[identity]--
		if counts[identity] < 0 {
			return false
		}
	}
	for _, count := range counts {
		if count != 0 {
			return false
		}
	}
	return true
}

func valuesEqualSlice(a, b []Value) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if !ValuesEqual(a[i], b[i]) {
			return false
		}
	}
	return true
}

// Assignment is one column production in an update. Expr takes precedence when
// non-nil; otherwise Value is used.
type Assignment struct {
	Column string
	Value  Value
	Expr   ValueExpression
}

func (a Assignment) Evaluate(row Row) Value {
	if a.Expr != nil {
		return a.Expr.EvalValue(row)
	}
	return a.Value
}

// Update is one ordered row update inside a transaction.
type Update struct {
	// RowID targets one stable row when non-empty.
	RowID string
	// Where is the old-row selection predicate. UNKNOWN and FALSE do not match.
	Where Predicate
	// Set applies ordered column assignments to each selected row.
	Set []Assignment
	// Replace, when non-nil, replaces the complete selected row.
	Replace Row
}

// NewRowUpdate creates an update addressed by stable row ID.
func NewRowUpdate(rowID string, changes map[string]Value) Update {
	u := Update{RowID: rowID}
	for column, value := range changes {
		u.Set = append(u.Set, Assignment{Column: column, Value: value})
	}
	sortAssignments(u.Set)
	return u
}

// NewPredicateUpdate creates an update selected by an old-row predicate.
func NewPredicateUpdate(where Predicate, changes map[string]Value) Update {
	u := Update{Where: where}
	for column, value := range changes {
		u.Set = append(u.Set, Assignment{Column: column, Value: value})
	}
	sortAssignments(u.Set)
	return u
}

// NewProductionUpdate creates a predicate-selected complete-row production.
func NewProductionUpdate(where Predicate, produced Row) Update {
	return Update{Where: where, Replace: produced}
}

func sortAssignments(assignments []Assignment) {
	sort.Slice(assignments, func(i, j int) bool {
		return assignments[i].Column < assignments[j].Column
	})
}

// Transaction is an ordered atomic batch of row updates.
type Transaction struct {
	ID      string
	Updates []Update
}

func (t Transaction) DisplayID(index int) string {
	if t.ID != "" {
		return t.ID
	}
	return fmt.Sprintf("tx-%d", index)
}

// Batch is the original ordered commit batch.
type Batch struct {
	Name         string
	Index        IndexConfig
	Transactions []Transaction
}

// Outcome is the observable result of one transaction.
type Outcome uint8

const (
	OutcomeCommitted Outcome = iota
	OutcomeConflict
	OutcomeFailed
)

func (o Outcome) String() string {
	switch o {
	case OutcomeCommitted:
		return "committed"
	case OutcomeConflict:
		return "conflict-rolled-back"
	default:
		return "failed-rolled-back"
	}
}

// ConflictInfo identifies a deferred unique-index violation.
type ConflictInfo struct {
	Key    []Value
	RowIDs []string
}

func (c *ConflictInfo) Equal(other *ConflictInfo) bool {
	if c == nil || other == nil {
		return c == other
	}
	if !valuesEqualSlice(c.Key, other.Key) {
		return false
	}
	if len(c.RowIDs) != len(other.RowIDs) {
		return false
	}
	seen := make(map[string]int, len(c.RowIDs))
	for _, id := range c.RowIDs {
		seen[id]++
	}
	for _, id := range other.RowIDs {
		seen[id]--
		if seen[id] < 0 {
			return false
		}
	}
	return true
}

// IndexDiff is the exact added/removed entry set between two snapshots.
type IndexDiff struct {
	Added   []Entry
	Removed []Entry
}

func (d IndexDiff) IsEmpty() bool { return len(d.Added) == 0 && len(d.Removed) == 0 }

// StepRecord is the observable result and index movement for one transaction.
type StepRecord struct {
	TxIndex     int
	TxID        string
	Outcome     Outcome
	Error       string
	Conflict    *ConflictInfo
	AppliedRows []string
	Committed   IndexDiff
	Attempted   IndexDiff
}

// Run is the result of applying one transaction order to one candidate table.
type Run struct {
	Candidate  int
	Order      []int
	Steps      []StepRecord
	ByTx       []StepRecord
	Cuts       []IndexSnapshot
	FinalTable Table
	FinalIndex IndexSnapshot
}

func CloneTable(in Table) Table {
	if in == nil {
		return Table{}
	}
	out := make(Table, len(in))
	for id, row := range in {
		out[id] = CloneRow(row)
	}
	return out
}

func CloneRow(in Row) Row {
	if in == nil {
		return Row{}
	}
	out := make(Row, len(in))
	for column, value := range in {
		out[column] = value
	}
	return out
}

func SortedRowIDs(table Table) []string {
	ids := make([]string, 0, len(table))
	for id := range table {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	return ids
}

func entryIdentity(entry Entry) string {
	values := make([]Value, 0, len(entry.Key)+1)
	values = append(values, StringValue(entry.RowID))
	values = append(values, entry.Key...)
	return EncodeKey(values)
}

func sortEntries(entries []Entry) {
	type sortItem struct {
		entry Entry
		key   string
	}
	items := make([]sortItem, len(entries))
	for i, entry := range entries {
		items[i] = sortItem{entry: entry, key: EncodeKey(entry.Key)}
	}
	sort.SliceStable(items, func(i, j int) bool {
		if items[i].key != items[j].key {
			return items[i].key < items[j].key
		}
		return items[i].entry.RowID < items[j].entry.RowID
	})
	for i, item := range items {
		entries[i] = item.entry
	}
}

// BuildIndex evaluates the partial predicate and projects the key columns.
// Only TriTrue rows enter the index; UNKNOWN and FALSE are excluded.
func BuildIndex(table Table, cfg IndexConfig) IndexSnapshot {
	return buildIndexSnapshot(table, cfg, true)
}

func buildIndexSnapshot(table Table, cfg IndexConfig, sorted bool) IndexSnapshot {
	entries := make([]Entry, 0, len(table))
	for _, rowID := range SortedRowIDs(table) {
		row := table[rowID]
		if cfg.Predicate != nil && cfg.Predicate.EvalPredicate(row) != TriTrue {
			continue
		}
		key := make([]Value, len(cfg.KeyColumns))
		for i, column := range cfg.KeyColumns {
			key[i] = ColumnExpr{Name: column}.EvalValue(row)
		}
		entries = append(entries, Entry{Key: key, RowID: rowID})
	}
	if sorted {
		sortEntries(entries)
	}
	return IndexSnapshot{Entries: entries}
}

func keyHasNull(key []Value) bool {
	for _, value := range key {
		if value.IsNull() {
			return true
		}
	}
	return false
}

// CheckUnique checks the deferred partial unique constraint at commit time.
func CheckUnique(snapshot IndexSnapshot, cfg IndexConfig) *ConflictInfo {
	firstOwner := make(map[string]string)
	for _, entry := range snapshot.Entries {
		if cfg.NullPolicy == NullsDistinct && keyHasNull(entry.Key) {
			continue
		}
		fingerprint := EncodeKey(entry.Key)
		if owner, exists := firstOwner[fingerprint]; exists && owner != entry.RowID {
			return &ConflictInfo{
				Key:    cloneValues(entry.Key),
				RowIDs: []string{owner, entry.RowID},
			}
		}
		firstOwner[fingerprint] = entry.RowID
	}
	return nil
}

// DiffIndex returns entries present only on one side.
func DiffIndex(before, after IndexSnapshot) IndexDiff {
	beforeSet := make(map[string]Entry, len(before.Entries))
	afterSet := make(map[string]Entry, len(after.Entries))
	for _, entry := range before.Entries {
		beforeSet[entryIdentity(entry)] = entry.clone()
	}
	for _, entry := range after.Entries {
		afterSet[entryIdentity(entry)] = entry.clone()
	}
	diff := IndexDiff{}
	for identity, entry := range afterSet {
		if _, ok := beforeSet[identity]; !ok {
			diff.Added = append(diff.Added, entry)
		}
	}
	for identity, entry := range beforeSet {
		if _, ok := afterSet[identity]; !ok {
			diff.Removed = append(diff.Removed, entry)
		}
	}
	sortEntries(diff.Added)
	sortEntries(diff.Removed)
	return diff
}

func sameStepObservable(expected, actual StepRecord) bool {
	if expected.Outcome != actual.Outcome {
		return false
	}
	if expected.Error != actual.Error {
		return false
	}
	return expected.Conflict.Equal(actual.Conflict)
}

func selectUpdateTargets(update Update, table Table) ([]string, error) {
	if update.RowID != "" {
		row, ok := table[update.RowID]
		if !ok {
			return nil, fmt.Errorf("row %q does not exist", update.RowID)
		}
		if update.Where != nil && update.Where.EvalPredicate(row) != TriTrue {
			return nil, nil
		}
		return []string{update.RowID}, nil
	}
	var targets []string
	for _, rowID := range SortedRowIDs(table) {
		row := table[rowID]
		if update.Where == nil || update.Where.EvalPredicate(row) == TriTrue {
			targets = append(targets, rowID)
		}
	}
	return targets, nil
}

type transactionUndo struct {
	savedRows map[string]Row
}

func newTransactionUndo() *transactionUndo {
	return &transactionUndo{savedRows: make(map[string]Row)}
}

func (u *transactionUndo) saveRow(table Table, rowID string) {
	if u == nil {
		return
	}
	if _, saved := u.savedRows[rowID]; !saved {
		u.savedRows[rowID] = CloneRow(table[rowID])
	}
}

func (u *transactionUndo) restore(table Table) {
	if u == nil {
		return
	}
	for rowID, row := range u.savedRows {
		table[rowID] = row
	}
}

func executeTransaction(txIndex int, tx Transaction, table Table, cfg IndexConfig) (StepRecord, IndexSnapshot) {
	return executeTransactionWithUndo(txIndex, tx, table, cfg, nil, true)
}

func executeTransactionWithUndo(txIndex int, tx Transaction, table Table, cfg IndexConfig, undo *transactionUndo, sortIndex bool) (StepRecord, IndexSnapshot) {
	record := StepRecord{
		TxIndex: txIndex,
		TxID:    tx.DisplayID(txIndex),
		Outcome: OutcomeCommitted,
	}
	for _, update := range tx.Updates {
		targets, err := selectUpdateTargets(update, table)
		if err != nil {
			record.Outcome = OutcomeFailed
			record.Error = err.Error()
			undo.restore(table)
			return record, IndexSnapshot{}
		}
		for _, rowID := range targets {
			undo.saveRow(table, rowID)
			row := table[rowID]
			if update.Replace != nil {
				replacement := CloneRow(update.Replace)
				table[rowID] = replacement
				row = replacement
			} else {
				oldRow := CloneRow(row)
				values := make([]Value, len(update.Set))
				for i, assignment := range update.Set {
					values[i] = assignment.Evaluate(oldRow)
				}
				for i, assignment := range update.Set {
					row[assignment.Column] = values[i]
				}
			}
			record.AppliedRows = append(record.AppliedRows, rowID)
		}
	}

	snapshot := buildIndexSnapshot(table, cfg, sortIndex)
	if conflict := CheckUnique(snapshot, cfg); conflict != nil {
		record.Outcome = OutcomeConflict
		record.Conflict = conflict
		undo.restore(table)
	}
	return record, snapshot
}

func validateOrder(n int, order []int, allowSubset bool) error {
	seen := make(map[int]bool, len(order))
	for _, txIndex := range order {
		if txIndex < 0 || txIndex >= n {
			return fmt.Errorf("transaction index %d out of range [0,%d)", txIndex, n)
		}
		if seen[txIndex] {
			return fmt.Errorf("duplicate transaction index %d", txIndex)
		}
		seen[txIndex] = true
	}
	if !allowSubset && len(order) != n {
		return fmt.Errorf("order has %d transactions, expected %d", len(order), n)
	}
	return nil
}

// ExecutePrefix applies an ordered prefix or complete permutation. A failed
// transaction discards its tentative table and index movement.
func ExecutePrefix(batch *Batch, initial Table, order []int) (*Run, error) {
	if batch == nil {
		return nil, fmt.Errorf("nil batch")
	}
	n := len(batch.Transactions)
	if err := validateOrder(n, order, true); err != nil {
		return nil, err
	}

	currentTable := CloneTable(initial)
	currentIndex := BuildIndex(currentTable, batch.Index)
	run := &Run{
		Order:      append([]int(nil), order...),
		ByTx:       make([]StepRecord, n),
		Cuts:       []IndexSnapshot{cloneSnapshot(currentIndex)},
		FinalTable: currentTable,
		FinalIndex: currentIndex,
	}

	for _, txIndex := range order {
		tx := batch.Transactions[txIndex]
		beforeIndex := currentIndex
		tentativeTable := CloneTable(currentTable)
		record, attemptedIndex := executeTransaction(txIndex, tx, tentativeTable, batch.Index)
		record.Attempted = DiffIndex(beforeIndex, attemptedIndex)

		if record.Outcome == OutcomeCommitted {
			record.Committed = record.Attempted
			currentTable = tentativeTable
			currentIndex = attemptedIndex
		} else {
			record.Committed = IndexDiff{}
		}

		run.Steps = append(run.Steps, record)
		run.ByTx[txIndex] = record
		run.Cuts = append(run.Cuts, cloneSnapshot(currentIndex))
	}

	run.FinalTable = currentTable
	run.FinalIndex = currentIndex
	return run, nil
}

// ExecuteOrder applies a complete permutation of the batch.
func ExecuteOrder(batch *Batch, initial Table, order []int) (*Run, error) {
	if batch == nil {
		return nil, fmt.Errorf("nil batch")
	}
	if err := validateOrder(len(batch.Transactions), order, false); err != nil {
		return nil, err
	}
	return ExecutePrefix(batch, initial, order)
}

func identityOrder(n int) []int {
	order := make([]int, n)
	for i := range order {
		order[i] = i
	}
	return order
}
