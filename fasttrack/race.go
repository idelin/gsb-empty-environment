package fasttrack

import "fmt"

// AccessKind identifies a memory access.
type AccessKind uint8

const (
	AccessRead AccessKind = iota + 1
	AccessWrite
)

func (k AccessKind) String() string {
	switch k {
	case AccessRead:
		return "read"
	case AccessWrite:
		return "write"
	default:
		return "unknown"
	}
}

// Conflict describes a prior access that is concurrent with the current
// access.  Clock is the prior thread-local event clock, which identifies the
// exact prior event in that thread.
type Conflict struct {
	Kind   AccessKind
	Thread int
	Clock  uint64
}

// Race describes a data race detected at one memory access.  Conflicts contains
// the prior accesses that are not ordered before the current access.  A write
// can conflict with several prior reads, so reporting a single conflict would
// lose useful diagnostic information.
type Race struct {
	Variable  int
	Kind      AccessKind
	Thread    int
	Clock     uint64
	Conflicts []Conflict
}

func (r *Race) String() string {
	if r == nil {
		return "<no race>"
	}
	return fmt.Sprintf("data race on variable %d: thread %d %s at clock %d conflicts with %v",
		r.Variable, r.Thread, r.Kind, r.Clock, r.Conflicts)
}

func cloneConflicts(conflicts []Conflict) []Conflict {
	return append([]Conflict(nil), conflicts...)
}
