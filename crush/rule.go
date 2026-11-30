package crush

import "fmt"

// Mode selects CRUSH's replica (firstn) or erasure-code (indep) stepping
// semantics.
type Mode uint8

const (
	// FirstN fills result slots compactly and shifts later replicas forward
	// when a retry is needed.
	FirstN Mode = iota
	// Indep keeps every result at its shard index.  A failed shard becomes
	// ItemNone and never shifts another shard.
	Indep
)

func (m Mode) String() string {
	switch m {
	case FirstN:
		return "firstn"
	case Indep:
		return "indep"
	default:
		return fmt.Sprintf("mode(%d)", m)
	}
}

// StepOp identifies one operation in the CRUSH rule virtual machine.
type StepOp uint8

const (
	OpTake StepOp = iota
	OpChoose
	OpChooseLeaf
	OpEmit
)

func (op StepOp) String() string {
	switch op {
	case OpTake:
		return "take"
	case OpChoose:
		return "choose"
	case OpChooseLeaf:
		return "chooseleaf"
	case OpEmit:
		return "emit"
	default:
		return fmt.Sprintf("op(%d)", op)
	}
}

// Step is one rule-VM instruction.
//
//   - OpTake selects one existing bucket by Item ID, or the first node of Type
//     when Type is set.
//   - OpChoose selects Count nodes of Type below the current working set.
//   - OpChooseLeaf selects leaf devices below the current working set while
//     keeping one leaf per failure domain of Type.
//   - OpEmit publishes the current working set as the placement result.
//
// Count zero means "use the requested placement size".
type Step struct {
	Op    StepOp
	Item  int
	Type  NodeType
	Count int
	Mode  Mode
}

// Take starts a rule at the bucket with the given item ID.
func Take(item int) Step {
	return Step{Op: OpTake, Item: item}
}

// TakeType starts a rule at the first node of the requested type.
func TakeType(typ NodeType) Step {
	return Step{Op: OpTake, Type: typ}
}

// Choose selects Count distinct nodes of the requested type using firstn
// semantics.  It does not descend to leaf devices; use ChooseLeaf for that.
func Choose(count int, typ NodeType) Step {
	return Step{Op: OpChoose, Type: typ, Count: count, Mode: FirstN}
}

// ChooseFirstN is an explicit-name alias for Choose.
func ChooseFirstN(count int, typ NodeType) Step { return Choose(count, typ) }

// ChooseIndep is Choose with fixed-slot indep semantics.
func ChooseIndep(count int, typ NodeType) Step {
	return Step{Op: OpChoose, Type: typ, Count: count, Mode: Indep}
}

// ChooseLeaf selects leaf devices using firstn semantics.
func ChooseLeaf(count int, failureDomain NodeType) Step {
	return Step{Op: OpChooseLeaf, Type: failureDomain, Count: count, Mode: FirstN}
}

// ChooseLeafFirstN is an explicit-name alias for ChooseLeaf.
func ChooseLeafFirstN(count int, failureDomain NodeType) Step {
	return ChooseLeaf(count, failureDomain)
}

// ChooseLeafIndep is ChooseLeaf with fixed-slot indep semantics.
func ChooseLeafIndep(count int, failureDomain NodeType) Step {
	return Step{Op: OpChooseLeaf, Type: failureDomain, Count: count, Mode: Indep}
}

// Emit publishes the current working set.
func Emit() Step {
	return Step{Op: OpEmit}
}

// Rule is a compiled CRUSH placement rule.  Size is the durable pool width
// (replicas for firstn, shards for indep); PlaceRule may override it with an
// explicit count.
type Rule struct {
	ID    int
	Name  string
	Size  int
	Steps []Step
}

// NewRule constructs a rule with the provided steps.
func NewRule(id int, name string, size int, steps ...Step) Rule {
	return Rule{ID: id, Name: name, Size: size, Steps: steps}
}

// ReplicatedRule builds the canonical replicated rule:
//
//	take root
//	chooseleaf firstn 0 type <failureDomain>
//	emit
func ReplicatedRule(rootID, replicas int, failureDomain NodeType) Rule {
	return NewRule(0, "replicated", replicas,
		Take(rootID),
		ChooseLeaf(0, failureDomain),
		Emit(),
	)
}

// ErasureRule builds the canonical erasure-code rule:
//
//	take root
//	chooseleaf indep 0 type <failureDomain>
//	emit
func ErasureRule(rootID, shards int, failureDomain NodeType) Rule {
	return NewRule(0, "erasure", shards,
		Take(rootID),
		ChooseLeafIndep(0, failureDomain),
		Emit(),
	)
}

// Validate checks the structural constraints understood by the rule VM.
func (r Rule) Validate() error {
	if len(r.Steps) == 0 {
		return fmt.Errorf("%w: no steps", ErrInvalidRule)
	}
	if r.Steps[0].Op != OpTake {
		return fmt.Errorf("%w: first step must be take", ErrInvalidRule)
	}
	if r.Size < 0 {
		return fmt.Errorf("%w: negative size", ErrInvalidRule)
	}

	emitted := false
	for i, step := range r.Steps {
		if emitted {
			return fmt.Errorf("%w: step after emit", ErrInvalidRule)
		}
		switch step.Op {
		case OpTake:
			if i != 0 {
				return fmt.Errorf("%w: take must be the first step", ErrInvalidRule)
			}
			if step.Item == ItemNone {
				return fmt.Errorf("%w: invalid take id", ErrInvalidRule)
			}
			if step.Type == TypeOSD {
				return fmt.Errorf("%w: take target must be a bucket", ErrInvalidRule)
			}
		case OpChoose, OpChooseLeaf:
			if step.Type == "" {
				return fmt.Errorf("%w: %s requires a type", ErrInvalidRule, step.Op)
			}
			if step.Count < 0 {
				return fmt.Errorf("%w: negative %s count", ErrInvalidRule, step.Op)
			}
			if step.Mode != FirstN && step.Mode != Indep {
				return fmt.Errorf("%w: invalid choose mode", ErrInvalidRule)
			}
		case OpEmit:
			emitted = true
		default:
			return fmt.Errorf("%w: unknown op %d", ErrInvalidRule, step.Op)
		}
	}
	return nil
}
