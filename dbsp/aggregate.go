package dbsp

import "cmp"

// Number is the set of numeric types supported by SumBy.
type Number interface {
	comparable
	~int | ~int8 | ~int16 | ~int32 | ~int64 |
		~uint | ~uint8 | ~uint16 | ~uint32 | ~uint64 | ~uintptr |
		~float32 | ~float64
}

// OrderedValue is the set of ordered types supported by MinBy and MaxBy.
type OrderedValue interface {
	comparable
	cmp.Ordered
}

// CountRow is one grouped COUNT result. Count is the weighted number of input
// occurrences in the group.
type CountRow[Group comparable] struct {
	Group Group
	Count int
}

// SumRow is one grouped SUM result.
type SumRow[Group comparable, Value Number] struct {
	Group Group
	Sum   Value
}

// ExtremeRow is one grouped MIN or MAX result.
type ExtremeRow[Group comparable, Value OrderedValue] struct {
	Group Group
	Value Value
}

// CountBy maintains COUNT(*) or COUNT of weighted rows by group key.
type CountBy[Group, Row comparable] struct {
	key    func(Row) Group
	groups map[Group]int
}

// NewCountBy creates a grouped count operator.
func NewCountBy[Group, Row comparable](key func(Row) Group) *CountBy[Group, Row] {
	if key == nil {
		panic("dbsp: count group key function must not be nil")
	}
	return &CountBy[Group, Row]{key: key, groups: make(map[Group]int)}
}

// Step applies a delta and returns group result-row updates.
func (a *CountBy[Group, Row]) Step(delta ZSet[Row]) ZSet[CountRow[Group]] {
	changes := make(map[Group]int)
	for row, weight := range delta {
		changes[a.key(row)] += weight
	}

	result := NewZSet[CountRow[Group]]()
	for group, change := range changes {
		oldCount := a.groups[group]
		newCount := oldCount + change
		if newCount == 0 {
			delete(a.groups, group)
		} else {
			a.groups[group] = newCount
		}

		if oldCount == newCount {
			continue
		}
		if oldCount != 0 {
			result.Add(CountRow[Group]{Group: group, Count: oldCount}, -1)
		}
		if newCount != 0 {
			result.Add(CountRow[Group]{Group: group, Count: newCount}, 1)
		}
	}
	return result
}

// Current returns the cumulative grouped count view.
func (a *CountBy[Group, Row]) Current() ZSet[CountRow[Group]] {
	result := NewZSet[CountRow[Group]]()
	for group, count := range a.groups {
		if count != 0 {
			result.Add(CountRow[Group]{Group: group, Count: count}, 1)
		}
	}
	return result
}

// CountByZSet fully evaluates grouped COUNT over a cumulative Z-set.
func CountByZSet[Group, Row comparable](input ZSet[Row], key func(Row) Group) ZSet[CountRow[Group]] {
	counts := make(map[Group]int)
	for row, weight := range input {
		counts[key(row)] += weight
	}
	result := NewZSet[CountRow[Group]]()
	for group, count := range counts {
		if count != 0 {
			result.Add(CountRow[Group]{Group: group, Count: count}, 1)
		}
	}
	return result
}

type sumState[Value Number] struct {
	count int
	sum   Value
}

// SumBy maintains weighted SUM by group. A group remains present while its
// weighted row count is nonzero, even if its sum is zero.
type SumBy[Group, Row comparable, Value Number] struct {
	key    func(Row) Group
	value  func(Row) Value
	groups map[Group]*sumState[Value]
}

// NewSumBy creates a grouped sum operator.
func NewSumBy[Group, Row comparable, Value Number](
	key func(Row) Group,
	value func(Row) Value,
) *SumBy[Group, Row, Value] {
	if key == nil || value == nil {
		panic("dbsp: sum key and value functions must not be nil")
	}
	return &SumBy[Group, Row, Value]{
		key:    key,
		value:  value,
		groups: make(map[Group]*sumState[Value]),
	}
}

// Step applies a delta and returns group SUM result-row updates.
func (a *SumBy[Group, Row, Value]) Step(delta ZSet[Row]) ZSet[SumRow[Group, Value]] {
	countChanges := make(map[Group]int)
	sumChanges := make(map[Group]Value)
	for row, weight := range delta {
		group := a.key(row)
		countChanges[group] += weight
		sumChanges[group] += Value(weight) * a.value(row)
	}

	result := NewZSet[SumRow[Group, Value]]()
	for group, countChange := range countChanges {
		state := a.groups[group]
		var oldSum Value
		oldPresent := state != nil && state.count != 0
		if state != nil {
			oldSum = state.sum
		} else {
			state = &sumState[Value]{}
			a.groups[group] = state
		}

		state.count += countChange
		state.sum += sumChanges[group]
		newPresent := state.count != 0

		if oldPresent {
			result.Add(SumRow[Group, Value]{Group: group, Sum: oldSum}, -1)
		}
		if newPresent {
			result.Add(SumRow[Group, Value]{Group: group, Sum: state.sum}, 1)
		}
		if !newPresent {
			delete(a.groups, group)
		}
	}
	return result
}

// Current returns the cumulative grouped sum view.
func (a *SumBy[Group, Row, Value]) Current() ZSet[SumRow[Group, Value]] {
	result := NewZSet[SumRow[Group, Value]]()
	for group, state := range a.groups {
		if state.count != 0 {
			result.Add(SumRow[Group, Value]{Group: group, Sum: state.sum}, 1)
		}
	}
	return result
}

// SumByZSet fully evaluates grouped SUM over a cumulative Z-set.
func SumByZSet[Group, Row comparable, Value Number](
	input ZSet[Row],
	key func(Row) Group,
	value func(Row) Value,
) ZSet[SumRow[Group, Value]] {
	states := make(map[Group]*sumState[Value])
	for row, weight := range input {
		group := key(row)
		state := states[group]
		if state == nil {
			state = &sumState[Value]{}
			states[group] = state
		}
		state.count += weight
		state.sum += Value(weight) * value(row)
	}

	result := NewZSet[SumRow[Group, Value]]()
	for group, state := range states {
		if state.count != 0 {
			result.Add(SumRow[Group, Value]{Group: group, Sum: state.sum}, 1)
		}
	}
	return result
}

type extremeState[Value OrderedValue] struct {
	values map[Value]int
}

// ExtremeBy maintains grouped MIN or MAX. Each metric value has its own total
// multiplicity, so deleting the current extremum removes only that value and
// the next extremum is found exactly.
type ExtremeBy[Group, Row comparable, Value OrderedValue] struct {
	key     func(Row) Group
	value   func(Row) Value
	maximum bool
	groups  map[Group]*extremeState[Value]
}

// NewMinBy creates a grouped MIN operator.
func NewMinBy[Group, Row comparable, Value OrderedValue](
	key func(Row) Group,
	value func(Row) Value,
) *ExtremeBy[Group, Row, Value] {
	return newExtremeBy(key, value, false)
}

// NewMaxBy creates a grouped MAX operator.
func NewMaxBy[Group, Row comparable, Value OrderedValue](
	key func(Row) Group,
	value func(Row) Value,
) *ExtremeBy[Group, Row, Value] {
	return newExtremeBy(key, value, true)
}

func newExtremeBy[Group, Row comparable, Value OrderedValue](
	key func(Row) Group,
	value func(Row) Value,
	maximum bool,
) *ExtremeBy[Group, Row, Value] {
	if key == nil || value == nil {
		panic("dbsp: extreme key and value functions must not be nil")
	}
	return &ExtremeBy[Group, Row, Value]{
		key:     key,
		value:   value,
		maximum: maximum,
		groups:  make(map[Group]*extremeState[Value]),
	}
}

// Step applies a delta and returns extremum result-row updates.
func (a *ExtremeBy[Group, Row, Value]) Step(delta ZSet[Row]) ZSet[ExtremeRow[Group, Value]] {
	changes := make(map[Group]map[Value]int)
	for row, weight := range delta {
		group := a.key(row)
		metric := a.value(row)
		if changes[group] == nil {
			changes[group] = make(map[Value]int)
		}
		changes[group][metric] += weight
	}

	result := NewZSet[ExtremeRow[Group, Value]]()
	for group, valueChanges := range changes {
		state := a.groups[group]
		var oldExtreme Value
		oldPresent := false
		if state != nil {
			oldExtreme, oldPresent = extremeValue(state.values, a.maximum)
		}

		if state == nil {
			state = &extremeState[Value]{values: make(map[Value]int)}
			a.groups[group] = state
		}
		for metric, change := range valueChanges {
			state.values[metric] += change
			if state.values[metric] == 0 {
				delete(state.values, metric)
			}
		}

		newExtreme, newPresent := extremeValue(state.values, a.maximum)
		if oldPresent && (!newPresent || oldExtreme != newExtreme) {
			result.Add(ExtremeRow[Group, Value]{Group: group, Value: oldExtreme}, -1)
		}
		if newPresent && (!oldPresent || oldExtreme != newExtreme) {
			result.Add(ExtremeRow[Group, Value]{Group: group, Value: newExtreme}, 1)
		}
		if !newPresent {
			delete(a.groups, group)
		}
	}
	return result
}

// Current returns the cumulative grouped MIN/MAX view.
func (a *ExtremeBy[Group, Row, Value]) Current() ZSet[ExtremeRow[Group, Value]] {
	result := NewZSet[ExtremeRow[Group, Value]]()
	for group, state := range a.groups {
		if extreme, ok := extremeValue(state.values, a.maximum); ok {
			result.Add(ExtremeRow[Group, Value]{Group: group, Value: extreme}, 1)
		}
	}
	return result
}

// MinByZSet fully evaluates grouped MIN over a cumulative Z-set.
func MinByZSet[Group, Row comparable, Value OrderedValue](
	input ZSet[Row],
	key func(Row) Group,
	value func(Row) Value,
) ZSet[ExtremeRow[Group, Value]] {
	return extremeByZSet(input, key, value, false)
}

// MaxByZSet fully evaluates grouped MAX over a cumulative Z-set.
func MaxByZSet[Group, Row comparable, Value OrderedValue](
	input ZSet[Row],
	key func(Row) Group,
	value func(Row) Value,
) ZSet[ExtremeRow[Group, Value]] {
	return extremeByZSet(input, key, value, true)
}

func extremeByZSet[Group, Row comparable, Value OrderedValue](
	input ZSet[Row],
	key func(Row) Group,
	value func(Row) Value,
	maximum bool,
) ZSet[ExtremeRow[Group, Value]] {
	groups := make(map[Group]map[Value]int)
	for row, weight := range input {
		group := key(row)
		metric := value(row)
		if groups[group] == nil {
			groups[group] = make(map[Value]int)
		}
		groups[group][metric] += weight
	}

	result := NewZSet[ExtremeRow[Group, Value]]()
	for group, values := range groups {
		if extreme, ok := extremeValue(values, maximum); ok {
			result.Add(ExtremeRow[Group, Value]{Group: group, Value: extreme}, 1)
		}
	}
	return result
}

func extremeValue[Value OrderedValue](counts map[Value]int, maximum bool) (Value, bool) {
	var best Value
	found := false
	for value, weight := range counts {
		if weight == 0 {
			continue
		}
		if !found || (maximum && value > best) || (!maximum && value < best) {
			best = value
			found = true
		}
	}
	return best, found
}
