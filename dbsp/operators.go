package dbsp

// Operator transforms one Z-set delta into another Z-set delta.
//
// Implementations may retain cumulative state. Step must not mutate its input
// delta. The returned map is owned by the operator caller and may be accumulated
// into a materialized output Z-set.
type Operator[In, Out comparable] interface {
	Step(delta ZSet[In]) ZSet[Out]
}

// Filter keeps delta entries whose row satisfies predicate. Weight signs are
// preserved, so deletion and update deltas are filtered using their own row
// value.
type Filter[T comparable] struct {
	Predicate func(T) bool
}

// NewFilter creates a selection operator.
func NewFilter[T comparable](predicate func(T) bool) *Filter[T] {
	if predicate == nil {
		panic("dbsp: filter predicate must not be nil")
	}
	return &Filter[T]{Predicate: predicate}
}

// Step applies selection to a delta batch.
func (f *Filter[T]) Step(delta ZSet[T]) ZSet[T] {
	result := NewZSet[T]()
	for value, weight := range delta {
		if f.Predicate(value) {
			result.Add(value, weight)
		}
	}
	return result
}

// FilterZSet fully evaluates selection over a cumulative Z-set. It is the
// reference implementation used by tests and by callers that need recomputation.
func FilterZSet[T comparable](input ZSet[T], predicate func(T) bool) ZSet[T] {
	result := NewZSet[T]()
	for value, weight := range input {
		if predicate(value) {
			result.Add(value, weight)
		}
	}
	return result
}

// Projection maps each input row to an output value and sums weights when
// several input rows project to the same value.
type Projection[Source, Target comparable] struct {
	Key func(Source) Target
}

// NewProject creates a projection operator.
func NewProject[Source, Target comparable](key func(Source) Target) *Projection[Source, Target] {
	if key == nil {
		panic("dbsp: projection key function must not be nil")
	}
	return &Projection[Source, Target]{Key: key}
}

// Step applies a projection to a delta batch.
func (p *Projection[Source, Target]) Step(delta ZSet[Source]) ZSet[Target] {
	result := NewZSet[Target]()
	for value, weight := range delta {
		result.Add(p.Key(value), weight)
	}
	return result
}

// ProjectZSet fully evaluates a projection over a cumulative Z-set.
func ProjectZSet[Source, Target comparable](input ZSet[Source], key func(Source) Target) ZSet[Target] {
	result := NewZSet[Target]()
	for value, weight := range input {
		result.Add(key(value), weight)
	}
	return result
}

// Distinct maintains the underlying projected multiplicities and emits only the
// presence transitions of each output value:
//
//	absent/non-positive -> positive: +1
//	positive -> zero/non-positive: -1
//
// Multiplicity changes that do not cross the presence boundary produce no
// distinct delta.
type Distinct[T comparable] struct {
	counts ZSet[T]
}

// NewDistinct creates a deduplication operator.
func NewDistinct[T comparable]() *Distinct[T] {
	return &Distinct[T]{counts: NewZSet[T]()}
}

// Step updates underlying multiplicities and emits critical flips.
func (d *Distinct[T]) Step(delta ZSet[T]) ZSet[T] {
	if d.counts == nil {
		d.counts = NewZSet[T]()
	}
	result := NewZSet[T]()
	for value, change := range delta {
		oldWeight := d.counts[value]
		newWeight := oldWeight + change
		if newWeight == 0 {
			delete(d.counts, value)
		} else {
			d.counts[value] = newWeight
		}

		wasPresent := oldWeight > 0
		isPresent := newWeight > 0
		switch {
		case !wasPresent && isPresent:
			result.Add(value, 1)
		case wasPresent && !isPresent:
			result.Add(value, -1)
		}
	}
	return result
}

// Current returns the cumulative distinct result as a one-weight Z-set.
func (d *Distinct[T]) Current() ZSet[T] {
	return DistinctZSet(d.counts)
}

// DistinctZSet fully evaluates deduplication over a cumulative positive
// multiplicity Z-set.
func DistinctZSet[T comparable](input ZSet[T]) ZSet[T] {
	result := NewZSet[T]()
	for value, weight := range input {
		if weight > 0 {
			result.Add(value, 1)
		}
	}
	return result
}

// composedOperator chains two unary operators. The output delta of the first is
// the input delta of the second in the same step.
type composedOperator[Input, Middle, Output comparable] struct {
	first  Operator[Input, Middle]
	second Operator[Middle, Output]
}

// Compose returns an operator equivalent to second(first(delta)).
func Compose[Input, Middle, Output comparable](
	first Operator[Input, Middle],
	second Operator[Middle, Output],
) Operator[Input, Output] {
	if first == nil || second == nil {
		panic("dbsp: cannot compose nil operators")
	}
	return &composedOperator[Input, Middle, Output]{first: first, second: second}
}

// Step runs both operators for one batch.
func (c *composedOperator[Input, Middle, Output]) Step(delta ZSet[Input]) ZSet[Output] {
	return c.second.Step(c.first.Step(delta))
}

// Pipeline runs one operator and accumulates its emitted deltas into the current
// materialized output Z-set.
type Pipeline[Input, Output comparable] struct {
	operator Operator[Input, Output]
	current  ZSet[Output]
}

// NewPipeline wraps an operator and tracks its cumulative output.
func NewPipeline[Input, Output comparable](operator Operator[Input, Output]) *Pipeline[Input, Output] {
	if operator == nil {
		panic("dbsp: pipeline operator must not be nil")
	}
	return &Pipeline[Input, Output]{operator: operator, current: NewZSet[Output]()}
}

// Step forwards a delta and accumulates the returned output delta.
func (p *Pipeline[Input, Output]) Step(delta ZSet[Input]) ZSet[Output] {
	output := p.operator.Step(delta)
	p.current.AddAll(output)
	return output
}

// Current returns a clone of the accumulated output.
func (p *Pipeline[Input, Output]) Current() ZSet[Output] {
	return p.current.Clone()
}
