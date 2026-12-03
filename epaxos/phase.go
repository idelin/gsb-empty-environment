package epaxos

// Phase is the durable protocol phase of one instance on one replica.
type Phase uint8

const (
	// PhaseEmpty means no local instance record exists.
	PhaseEmpty Phase = iota
	// PhasePreAccepted means a PreAccept tuple was persisted.
	PhasePreAccepted
	// PhaseAccepted means a standard Accept ballot was accepted.
	PhaseAccepted
	// PhaseCommitted means the instance has a commit decision and is eligible
	// for deterministic execution.
	PhaseCommitted
)

// String returns the stable protocol name.
func (p Phase) String() string {
	switch p {
	case PhasePreAccepted:
		return "PreAccepted"
	case PhaseAccepted:
		return "Accepted"
	case PhaseCommitted:
		return "Committed"
	default:
		return "Empty"
	}
}
