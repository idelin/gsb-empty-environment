package epaxos

import "sync"

// NodeConfig configures one protocol replica.
type NodeConfig struct {
	ID       NodeID
	N        int
	Detector ConflictDetector
	Machine  StateMachine
}

// Node is one EPaxos replica's protocol state machine.
//
// All exported Handle methods are safe for concurrent use. The package does
// not prescribe networking: an embedder may call these methods from its
// transport receive loop or drive an in-process Cluster.
type Node struct {
	config NodeConfig

	mu       sync.RWMutex
	records  map[InstanceID]*InstanceView
	promises map[InstanceID]Ballot
	nextNum  uint64

	executor *Executor
}

// NewNode creates a replica. A nil detector defaults to exact Key intersection.
func NewNode(config NodeConfig) *Node {
	if config.Detector == nil {
		config.Detector = KeySetConflictDetector{}
	}
	node := &Node{
		config:   config,
		records:  make(map[InstanceID]*InstanceView),
		promises: make(map[InstanceID]Ballot),
	}
	if config.Machine != nil {
		node.executor = NewExecutor(config.Machine)
	}
	return node
}

// ID returns the replica ID.
func (n *Node) ID() NodeID {
	return n.config.ID
}

// Detector returns the conflict detector.
func (n *Node) Detector() ConflictDetector {
	return n.config.Detector
}

// SetMachine attaches a state machine and its deterministic executor.
func (n *Node) SetMachine(machine StateMachine) {
	n.mu.Lock()
	defer n.mu.Unlock()
	n.config.Machine = machine
	n.executor = NewExecutor(machine)
}

// Executor returns the node's executor, or nil if no state machine was set.
func (n *Node) Executor() *Executor {
	n.mu.RLock()
	defer n.mu.RUnlock()
	return n.executor
}

// AllocateInstance allocates the next instance in this leader's namespace.
func (n *Node) AllocateInstance() InstanceID {
	n.mu.Lock()
	defer n.mu.Unlock()
	n.nextNum++
	return InstanceID{Leader: n.config.ID, Number: n.nextNum}
}

// BeginCommand allocates an instance and computes the leader's initial
// dependency attributes from all locally known conflicting instances,
// including non-committed PreAccepted records as required by EPaxos.
func (n *Node) BeginCommand(command *Command) PreAcceptRequest {
	instance := n.AllocateInstance()
	attrs := n.initialAttributes(command)
	return PreAcceptRequest{
		From:     n.config.ID,
		Instance: instance,
		Command:  cloneCommand(command),
		Attrs:    attrs,
	}
}

func (n *Node) initialAttributes(command *Command) Attributes {
	n.mu.RLock()
	defer n.mu.RUnlock()
	return n.mergeLocalAttributesLocked(command, Attributes{Seq: 1})
}

// HandlePreAccept processes a PreAccept message and returns the replica's
// merged dependency suggestion.
func (n *Node) HandlePreAccept(request PreAcceptRequest) PreAcceptResponse {
	n.mu.Lock()
	defer n.mu.Unlock()

	response := PreAcceptResponse{From: n.config.ID, Instance: request.Instance}
	if request.Command == nil {
		response.OK = false
		response.Reason = "PreAccept requires a command"
		return response
	}

	if promised, ok := n.promises[request.Instance]; ok && CompareBallot(request.Ballot, promised) < 0 {
		response.OK = false
		response.Ballot = promised
		response.Reason = "PreAccept ballot preempted by explicit Prepare"
		return response
	}

	if existing, ok := n.records[request.Instance]; ok {
		if !CommandsEqual(existing.Command, request.Command) {
			response.OK = false
			response.Phase = existing.Phase
			response.Ballot = existing.Ballot
			response.Reason = "instance already contains a different command"
			return response
		}
		response.OK = true
		response.Attrs = existing.Attrs.Clone()
		response.Phase = existing.Phase
		response.Ballot = existing.Ballot
		return response
	}

	attrs := n.mergeLocalAttributesLocked(request.Command, request.Attrs)
	record := &InstanceView{
		ID:      request.Instance,
		Command: cloneCommand(request.Command),
		Attrs:   attrs,
		Phase:   PhasePreAccepted,
		Ballot:  request.Ballot,
	}
	n.records[request.Instance] = record

	response.OK = true
	response.Attrs = attrs.Clone()
	response.Phase = PhasePreAccepted
	response.Ballot = request.Ballot
	return response
}

// HandlePrepare implements the acceptor side of explicit recovery. A higher
// ballot wins the promise; the current instance record is returned for
// coordinator adjudication without changing its phase.
func (n *Node) HandlePrepare(request PrepareRequest) PrepareResponse {
	n.mu.Lock()
	defer n.mu.Unlock()

	response := PrepareResponse{
		From:     n.config.ID,
		Instance: request.Instance,
		Ballot:   request.Ballot,
	}
	promised := n.promises[request.Instance]
	if CompareBallot(request.Ballot, promised) < 0 {
		response.OK = false
		response.Promised = promised
		response.Reason = "stale Prepare ballot"
		if record, ok := n.records[request.Instance]; ok {
			response.Record = record.Clone()
		}
		return response
	}

	n.promises[request.Instance] = request.Ballot
	response.OK = true
	response.Promised = request.Ballot
	if record, ok := n.records[request.Instance]; ok {
		response.Record = record.Clone()
	}
	return response
}

// HandleAccept processes a standard Paxos Accept at a non-zero ballot.
func (n *Node) HandleAccept(request AcceptRequest) AcceptResponse {
	n.mu.Lock()
	defer n.mu.Unlock()

	response := AcceptResponse{
		From:     n.config.ID,
		Instance: request.Instance,
		Ballot:   request.Ballot,
	}
	if request.Ballot.IsZero() {
		response.OK = false
		response.Reason = "Accept requires a non-zero ballot"
		return response
	}

	promised := n.promises[request.Instance]
	if CompareBallot(request.Ballot, promised) < 0 {
		response.OK = false
		response.Promised = promised
		if record, ok := n.records[request.Instance]; ok {
			response.AcceptedBallot = record.Ballot
			response.Phase = record.Phase
		}
		response.Reason = "Accept ballot preempted by a higher Prepare"
		return response
	}

	if existing, ok := n.records[request.Instance]; ok {
		if existing.Phase == PhaseCommitted {
			if CommandsEqual(existing.Command, request.Command) && existing.Attrs.Equal(request.Attrs) {
				response.OK = true
				response.Promised = request.Ballot
				response.AcceptedBallot = existing.Ballot
				response.Phase = PhaseCommitted
				return response
			}
			response.OK = false
			response.Promised = request.Ballot
			response.AcceptedBallot = existing.Ballot
			response.Phase = PhaseCommitted
			response.Reason = "committed instance cannot be overwritten"
			return response
		}
		if request.Command != nil && !CommandsEqual(existing.Command, request.Command) {
			response.OK = false
			response.Promised = request.Ballot
			response.AcceptedBallot = existing.Ballot
			response.Phase = existing.Phase
			response.Reason = "Accept command differs from PreAccepted command"
			return response
		}
	}

	n.promises[request.Instance] = request.Ballot
	record := n.records[request.Instance]
	if record == nil {
		record = &InstanceView{ID: request.Instance}
		n.records[request.Instance] = record
	}
	if request.Command != nil {
		record.Command = cloneCommand(request.Command)
	}
	record.Attrs = NormalizeAttributes(request.Attrs)
	record.Ballot = request.Ballot
	record.Phase = PhaseAccepted
	record.FastPath = false

	response.OK = true
	response.Promised = request.Ballot
	response.AcceptedBallot = request.Ballot
	response.Phase = PhaseAccepted
	return response
}

// HandleCommit applies a commit certificate. Committed records are immutable
// and duplicate commits are idempotent when they carry the same tuple.
func (n *Node) HandleCommit(request CommitRequest) CommitResponse {
	n.mu.Lock()
	defer n.mu.Unlock()

	response := CommitResponse{From: n.config.ID, Instance: request.Instance}
	record := n.records[request.Instance]
	if record == nil && request.Command == nil {
		response.OK = false
		response.Reason = "Commit for unknown instance without command"
		return response
	}
	if record == nil {
		record = &InstanceView{ID: request.Instance}
		n.records[request.Instance] = record
	}

	if record.Phase == PhaseCommitted {
		if request.Command != nil && !CommandsEqual(record.Command, request.Command) {
			response.OK = false
			response.Phase = PhaseCommitted
			response.Reason = "committed command mismatch"
			return response
		}
		if len(request.Attrs.Deps) > 0 || request.Attrs.Seq != 0 {
			if !record.Attrs.Equal(request.Attrs) {
				response.OK = false
				response.Phase = PhaseCommitted
				response.Reason = "committed attributes mismatch"
				return response
			}
		}
		response.OK = true
		response.Phase = PhaseCommitted
		return response
	}

	if request.Command != nil {
		if record.Command != nil && !CommandsEqual(record.Command, request.Command) {
			response.OK = false
			response.Phase = record.Phase
			response.Reason = "Commit command conflicts with local instance"
			return response
		}
		record.Command = cloneCommand(request.Command)
	}
	if len(request.Attrs.Deps) > 0 || request.Attrs.Seq != 0 {
		record.Attrs = NormalizeAttributes(request.Attrs)
	}
	record.Phase = PhaseCommitted
	record.FastPath = request.Fast
	if !request.Ballot.IsZero() {
		record.Ballot = request.Ballot
	}

	response.OK = true
	response.Phase = PhaseCommitted
	return response
}

// Record returns a cloned local record.
func (n *Node) Record(instance InstanceID) (*InstanceView, bool) {
	n.mu.RLock()
	defer n.mu.RUnlock()
	record, ok := n.records[instance]
	if !ok {
		return nil, false
	}
	return record.Clone(), true
}

// Records returns all local records in deterministic InstanceID order.
func (n *Node) Records() []*InstanceView {
	n.mu.RLock()
	records := make([]*InstanceView, 0, len(n.records))
	for _, record := range n.records {
		records = append(records, record.Clone())
	}
	n.mu.RUnlock()
	sortInstanceViews(records)
	return records
}

// CommittedRecords returns all locally committed records in deterministic order.
func (n *Node) CommittedRecords() []*InstanceView {
	records := n.Records()
	committed := make([]*InstanceView, 0, len(records))
	for _, record := range records {
		if record.Phase == PhaseCommitted {
			committed = append(committed, record)
		}
	}
	return committed
}

// PromisedBallot returns the instance's current promise.
func (n *Node) PromisedBallot(instance InstanceID) Ballot {
	n.mu.RLock()
	defer n.mu.RUnlock()
	return n.promises[instance]
}

func (n *Node) mergeLocalAttributesLocked(command *Command, incoming Attributes) Attributes {
	merged := NormalizeAttributes(incoming)
	for instance, record := range n.records {
		if record.Command == nil {
			continue
		}
		if !n.config.Detector.Conflicts(command, record.Command) {
			continue
		}
		merged.Deps = append(merged.Deps, instance)
		sequence := record.Attrs.Seq + 1
		if sequence > merged.Seq {
			merged.Seq = sequence
		}
	}
	return NormalizeAttributes(merged)
}

func sortInstanceViews(records []*InstanceView) {
	for i := 0; i < len(records); i++ {
		for j := i + 1; j < len(records); j++ {
			if CompareInstanceID(records[j].ID, records[i].ID) < 0 {
				records[i], records[j] = records[j], records[i]
			}
		}
	}
}
