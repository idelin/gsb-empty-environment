package preemption

import "errors"

var (
	ErrPreemptionPolicyNever  = errors.New("preemption is forbidden because PreemptionPolicy is Never")
	ErrNoCandidate            = errors.New("no feasible preemption candidate")
	ErrInvalidRequest         = errors.New("invalid preemption request")
	ErrVictimPriorityNotLower = errors.New("victim priority must be strictly lower than preemptor priority")
)
