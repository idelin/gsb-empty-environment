// Package mglock is a zero-dependency multi-granularity lock manager.
//
// It maintains the five classical multi-granularity lock modes (IS, IX, S,
// SIX, X) together with their full 5x5 compatibility matrix, enforces
// intention-lock ancestry rules across the database / table / page / row
// hierarchy, and resolves conflicts with the asymmetric Wound-Wait policy so
// that deadlocks are impossible without any global deadlock detector.
package mglock

// Mode is one of the five multi-granularity lock modes.
type Mode uint8

const (
	// IS is an intention-shared lock: descendants will be read (S locked).
	IS Mode = iota
	// IX is an intention-exclusive lock: descendants will be modified.
	IX
	// S is a shared lock: the resource itself is read.
	S
	// SIX is a shared+intention-exclusive lock: read the resource itself and
	// modify some of its descendants.
	SIX
	// X is an exclusive lock: the resource itself is modified.
	X
)

// String renders the conventional short name of a lock mode.
func (m Mode) String() string {
	switch m {
	case IS:
		return "IS"
	case IX:
		return "IX"
	case S:
		return "S"
	case SIX:
		return "SIX"
	case X:
		return "X"
	default:
		return "Mode(?)"
	}
}

// compatibility[requested][granted] reports whether a newly requested mode is
// compatible with a mode already held on the same resource by another
// transaction. Rows/columns are ordered IS, IX, S, SIX, X as in the classical
// Silberschatz multi-granularity compatibility matrix.
var compatibility = [5][5]bool{
	// held:  IS    IX    S     SIX   X
	{true, true, true, true, false},     // requested IS
	{true, true, false, false, false},   // requested IX
	{true, false, true, false, false},   // requested S
	{true, false, false, false, false},  // requested SIX
	{false, false, false, false, false}, // requested X
}

// Compatible reports whether modes a and b may be held concurrently on the
// same resource by two different transactions.
func Compatible(a, b Mode) bool {
	return compatibility[a][b]
}

// conversion[held][requested] gives the resulting mode when a transaction that
// already holds mode "held" requests mode "requested" on the same resource.
// A value of false means the pair is not a legal single-resource conversion:
// the request must instead wait for the conflicting external holders as an
// upgrade (for example S -> X when other S holders exist).
var conversion = [5][5]struct {
	mode Mode
	ok   bool
}{
	// requested: IS            IX            S             SIX           X
	{{IS, true}, {IX, true}, {S, true}, {SIX, true}, {X, true}},     // held IS
	{{IX, true}, {IX, true}, {SIX, true}, {SIX, true}, {X, true}},   // held IX
	{{S, true}, {SIX, true}, {S, true}, {SIX, true}, {X, false}},    // held S
	{{SIX, true}, {SIX, true}, {SIX, true}, {SIX, true}, {X, true}}, // held SIX
	{{X, true}, {X, true}, {X, true}, {X, true}, {X, true}},         // held X
}

// Convert combines two modes held/requested by the same transaction on one
// resource. ok is false only for the S -> X upgrade, which cannot be expressed
// purely by mode composition because other S holders must first be dealt with
// through the Wound-Wait arbitration path.
func Convert(held, requested Mode) (result Mode, ok bool) {
	entry := conversion[held][requested]
	return entry.mode, entry.ok
}

// intentionMode returns the intention mode that must be held on every
// ancestor of a resource that is about to be locked with m:
//   - IS/S style access requires at least IS on ancestors;
//   - IX/SIX/X style access requires at least IX on ancestors.
func intentionMode(m Mode) Mode {
	if m == IX || m == SIX || m == X {
		return IX
	}
	return IS
}

// intentionSatisfied reports whether an ancestor mode held by a transaction is
// strong enough to support a descendant request whose required intention mode
// is need (IS or IX). IX ancestors satisfy IS requirements as well.
func intentionSatisfied(held, need Mode) bool {
	if need == IX {
		return held == IX || held == SIX || held == X
	}
	return true
}
