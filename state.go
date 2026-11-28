package zero3

import "fmt"

// ParamState is the lifecycle state of the full (unsharded) parameter.
type ParamState uint8

const (
	// NOT_AVAILABLE means only the parameter's owner shard is resident.  The
	// full parameter must be gathered before an operator may consume it.
	NOT_AVAILABLE ParamState = iota
	// INFLIGHT means an AllGather has been issued but the full parameter is
	// not yet safe to consume.  It is not a valid eviction target.
	INFLIGHT
	// AVAILABLE means the full parameter is resident and may be referenced by
	// a module or held by a prefetch reservation.
	AVAILABLE
)

// Lower-case aliases are convenient in Go code while the upper-case names
// mirror the lifecycle terms used by ZeRO-3.
const (
	NotAvailable = NOT_AVAILABLE
	InFlight     = INFLIGHT
	Inflight     = INFLIGHT
	Available    = AVAILABLE
)

// ParameterState is an alias retained for integrations that use the longer
// type name.
type ParameterState = ParamState

func (s ParamState) String() string {
	switch s {
	case NOT_AVAILABLE:
		return "NOT_AVAILABLE"
	case INFLIGHT:
		return "INFLIGHT"
	case AVAILABLE:
		return "AVAILABLE"
	default:
		return fmt.Sprintf("ParamState(%d)", uint8(s))
	}
}

// Phase identifies which half of the training step a hook belongs to.
type Phase uint8

const (
	PhaseForward Phase = iota
	PhaseBackward
)

func (p Phase) String() string {
	if p == PhaseBackward {
		return "backward"
	}
	return "forward"
}

// HookKind distinguishes a pre-hook from a post-hook.
type HookKind uint8

const (
	PreHookKind HookKind = iota
	PostHookKind
)

func (k HookKind) String() string {
	if k == PostHookKind {
		return "post"
	}
	return "pre"
}
