package dbsp

// Table is the cumulative Z-set state of one source relation.
//
// A Table is not itself an operator: callers generate a step delta, apply it to
// the table, and pass the same delta through the incremental operator graph.
// Current returns a copy so callers can safely use it as a full-recomputation
// oracle.
type Table[T comparable] struct {
	current ZSet[T]
}

// NewTable creates an empty source table.
func NewTable[T comparable]() *Table[T] {
	return &Table[T]{current: NewZSet[T]()}
}

// Current returns a clone of the cumulative table multiplicity.
func (t *Table[T]) Current() ZSet[T] {
	if t.current == nil {
		return NewZSet[T]()
	}
	return t.current.Clone()
}

// Weight returns the current multiplicity of one row.
func (t *Table[T]) Weight(value T) int {
	if t.current == nil {
		return 0
	}
	return t.current.Weight(value)
}

// Apply merges a step delta into the source table. Zero resulting weights are
// eliminated.
func (t *Table[T]) Apply(delta ZSet[T]) {
	if t.current == nil {
		t.current = NewZSet[T]()
	}
	t.current.AddAll(delta)
}

// Insert returns and applies a +1 insertion delta.
func (t *Table[T]) Insert(value T) ZSet[T] {
	delta := NewZSet[T]().Add(value, 1)
	t.Apply(delta)
	return delta
}

// Delete returns and applies a -1 deletion delta for one occurrence.
func (t *Table[T]) Delete(value T) ZSet[T] {
	delta := NewZSet[T]().Add(value, -1)
	t.Apply(delta)
	return delta
}

// Update returns and applies a change from old to next as -old +next. If old
// and next are equal, the returned delta is empty and the table is unchanged.
func (t *Table[T]) Update(old, next T) ZSet[T] {
	delta := NewZSet[T]()
	delta.Add(old, -1)
	delta.Add(next, 1)
	t.Apply(delta)
	return delta
}
