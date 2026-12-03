package grllgr

import "time"

// Phase is the per-family GR/LLGR session transition phase.
type Phase string

const (
	// PhaseDown means no GR/LLGR retention is active for the family.
	PhaseDown Phase = "down"

	// PhaseUp means the BGP session is connected and EOR/reconciliation done.
	PhaseUp Phase = "up"

	// PhaseGRStale means TCP is down and RFC 4724 RestartTimer is running.
	PhaseGRStale Phase = "gr-stale"

	// PhaseLLGRStale means RestartTimer expired and RFC 9494 window is active.
	PhaseLLGRStale Phase = "llgr-stale"

	// PhaseReconcile means the session reconnected and EOR/deferral is pending.
	PhaseReconcile Phase = "selection-deferral"

	// PhaseExpired means all retained stale state for the family was cleaned.
	PhaseExpired Phase = "expired"
)

// String returns the phase name.
func (p Phase) String() string {
	return string(p)
}

type familyRuntime struct {
	family           Family
	capabilities     FamilyCapabilities
	phase            Phase
	dropAt           time.Time
	restartDeadline  time.Time
	llgrDeadline     time.Time
	deferralDeadline time.Time
	eorReceived      bool
	eorAt            time.Time
	lastReconcileAt  time.Time
	reconciledGen    uint64
}

type session struct {
	config     PeerConfig
	generation uint64
	connected  bool
	families   map[Family]*familyRuntime
}

// FamilyStatus is an immutable snapshot of one address-family state machine.
type FamilyStatus struct {
	Family           Family
	Phase            Phase
	EORReceived      bool
	DropAt           time.Time
	RestartDeadline  time.Time
	LLGRDeadline     time.Time
	DeferralDeadline time.Time
	RouteCount       int
}

// PeerStatus is an immutable snapshot of one adjacency.
type PeerStatus struct {
	ID         string
	Connected  bool
	Generation uint64
	Families   []FamilyStatus
}
