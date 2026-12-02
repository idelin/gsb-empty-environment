package dbsp

// Join is a stateful inner equi-join between two Z-set streams.
//
// For one step with deltas ΔA and ΔB and previous cumulative states A_prev and
// B_prev, the emitted delta is exactly:
//
//	ΔA ⋈ B_prev + A_prev ⋈ ΔB + ΔA ⋈ ΔB
//
// The two previous states are used for the first two terms. The cross term is
// included separately so changes arriving on both sides in the same batch are
// neither missed nor counted twice.
type Join[Left, Right, Key, Output comparable] struct {
	leftKey  func(Left) Key
	rightKey func(Right) Key
	combine  func(Left, Right) Output

	left  ZSet[Left]
	right ZSet[Right]
}

// NewJoin creates an incremental equi-join. Key functions extract the equality
// key; combine produces the joined output row.
func NewJoin[Left, Right, Key, Output comparable](
	leftKey func(Left) Key,
	rightKey func(Right) Key,
	combine func(Left, Right) Output,
) *Join[Left, Right, Key, Output] {
	if leftKey == nil || rightKey == nil || combine == nil {
		panic("dbsp: join key and combine functions must not be nil")
	}
	return &Join[Left, Right, Key, Output]{
		leftKey:  leftKey,
		rightKey: rightKey,
		combine:  combine,
		left:     NewZSet[Left](),
		right:    NewZSet[Right](),
	}
}

// Apply processes one batch containing independent left and right deltas.
// Either delta may be empty.
func (j *Join[Left, Right, Key, Output]) Apply(leftDelta ZSet[Left], rightDelta ZSet[Right]) ZSet[Output] {
	if j.left == nil {
		j.left = NewZSet[Left]()
	}
	if j.right == nil {
		j.right = NewZSet[Right]()
	}

	result := NewZSet[Output]()

	// ΔA ⋈ B_prev
	addJoinProducts(result, leftDelta, j.right, j.leftKey, j.rightKey, j.combine)

	// A_prev ⋈ ΔB
	addJoinProducts(result, j.left, rightDelta, j.leftKey, j.rightKey, j.combine)

	// ΔA ⋈ ΔB: same-batch cross changes.
	addJoinProducts(result, leftDelta, rightDelta, j.leftKey, j.rightKey, j.combine)

	// Advance both cumulative states only after all previous-state terms use
	// the pre-step maps.
	j.left.AddAll(leftDelta)
	j.right.AddAll(rightDelta)
	return result
}

// LeftCurrent returns a clone of the cumulative left input state.
func (j *Join[Left, Right, Key, Output]) LeftCurrent() ZSet[Left] {
	return j.left.Clone()
}

// RightCurrent returns a clone of the cumulative right input state.
func (j *Join[Left, Right, Key, Output]) RightCurrent() ZSet[Right] {
	return j.right.Clone()
}

// Current returns the cumulative join result by fully joining the retained
// left and right states.
func (j *Join[Left, Right, Key, Output]) Current() ZSet[Output] {
	return JoinZSet(j.left, j.right, j.leftKey, j.rightKey, j.combine)
}

// JoinZSet fully evaluates an inner equi-join over cumulative Z-sets.
func JoinZSet[Left, Right, Key, Output comparable](
	left ZSet[Left],
	right ZSet[Right],
	leftKey func(Left) Key,
	rightKey func(Right) Key,
	combine func(Left, Right) Output,
) ZSet[Output] {
	result := NewZSet[Output]()
	addJoinProducts(result, left, right, leftKey, rightKey, combine)
	return result
}

func addJoinProducts[Left, Right, Key, Output comparable](
	result ZSet[Output],
	left ZSet[Left],
	right ZSet[Right],
	leftKey func(Left) Key,
	rightKey func(Right) Key,
	combine func(Left, Right) Output,
) {
	rightByKey := make(map[Key][]Entry[Right], len(right))
	for value, weight := range right {
		if weight == 0 {
			continue
		}
		key := rightKey(value)
		rightByKey[key] = append(rightByKey[key], Entry[Right]{Value: value, Weight: weight})
	}

	for leftValue, leftWeight := range left {
		if leftWeight == 0 {
			continue
		}
		for _, rightEntry := range rightByKey[leftKey(leftValue)] {
			output := combine(leftValue, rightEntry.Value)
			result.Add(output, leftWeight*rightEntry.Weight)
		}
	}
}
