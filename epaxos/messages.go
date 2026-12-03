package epaxos

// InstanceView is an immutable-ish snapshot of one instance on one replica.
type InstanceView struct {
	ID       InstanceID
	Command  *Command
	Attrs    Attributes
	Phase    Phase
	Ballot   Ballot
	FastPath bool
}

// Clone returns a deep copy including command slices.
func (v *InstanceView) Clone() *InstanceView {
	if v == nil {
		return nil
	}
	clone := *v
	clone.Command = cloneCommand(v.Command)
	clone.Attrs = v.Attrs.Clone()
	return &clone
}

// FastVote is one replica's PreAccept result used by the Fast-Path decision.
type FastVote struct {
	Node   NodeID
	OK     bool
	Attrs  Attributes
	Reason string
}

// FastPathResult is the deterministic outcome of a Fast-Path quorum check.
type FastPathResult struct {
	Fast       bool
	Quorum     int
	Responses  int
	Agreeing   []NodeID
	Attributes Attributes
	Reason     string
}

// PreAcceptRequest is the first EPaxos phase message.
type PreAcceptRequest struct {
	From     NodeID
	Instance InstanceID
	Command  *Command
	Attrs    Attributes
	Ballot   Ballot
}

// PreAcceptResponse carries the replica's locally merged attributes.
type PreAcceptResponse struct {
	From     NodeID
	Instance InstanceID
	OK       bool
	Attrs    Attributes
	Phase    Phase
	Ballot   Ballot
	Reason   string
}

// AcceptRequest is the standard Paxos slow-path message.
type AcceptRequest struct {
	From     NodeID
	Instance InstanceID
	Ballot   Ballot
	Command  *Command
	Attrs    Attributes
}

// AcceptResponse reports whether the acceptor adopted the ballot/value.
type AcceptResponse struct {
	From           NodeID
	Instance       InstanceID
	OK             bool
	Ballot         Ballot
	Promised       Ballot
	AcceptedBallot Ballot
	Phase          Phase
	Reason         string
}

// CommitRequest finalizes an instance after Fast or Slow Path.
type CommitRequest struct {
	From     NodeID
	Instance InstanceID
	Ballot   Ballot
	Command  *Command
	Attrs    Attributes
	Fast     bool
}

// CommitResponse acknowledges a commit.
type CommitResponse struct {
	From     NodeID
	Instance InstanceID
	OK       bool
	Phase    Phase
	Reason   string
}

// PrepareRequest is the explicit crash-recovery Prepare for one instance.
type PrepareRequest struct {
	From     NodeID
	Ballot   Ballot
	Instance InstanceID
}

// PrepareResponse returns the local promise and the undecided/decided record.
type PrepareResponse struct {
	From     NodeID
	Instance InstanceID
	OK       bool
	Ballot   Ballot
	Promised Ballot
	Record   *InstanceView
	Reason   string
}
