package quorum

import (
	"fmt"
	"sort"
)

// Role is a replica's protocol role.
type Role int

const (
	// RoleFollower is a replica not currently leading.
	RoleFollower Role = iota
	// RoleCandidate is running a Prepare for a new epoch.
	RoleCandidate
	// RoleLeader is serving client writes/reads after recovery.
	RoleLeader
)

// String returns the role name.
func (r Role) String() string {
	switch r {
	case RoleLeader:
		return "leader"
	case RoleCandidate:
		return "candidate"
	default:
		return "follower"
	}
}

// OpResult is the terminal outcome of a client write or read operation.
type OpResult struct {
	OpID     uint64
	Ok       bool
	Err      error
	Version  Version
	Data     []byte
	Repaired bool
}

// NodeEvent is an observability record emitted by a replica.
type NodeEvent struct {
	At     int64
	Type   string
	Node   NodeID
	Epoch  uint64
	Detail string
}

// Host is the environment the Node runs in. The deterministic Cluster
// implements it; a real transport could implement the same hooks.
type Host interface {
	// HostNow returns the current logical simulation time in ticks.
	HostNow() int64
	// SendRequest hands an RPC request to the transport.
	SendRequest(req *Request)
	// ScheduleTimer schedules an RPC timeout callback.
	ScheduleTimer(at int64, node NodeID, rpcID uint64)
	// ClientOpComplete delivers a terminal client operation result.
	ClientOpComplete(opID uint64, res OpResult)
	// PrepareComplete delivers the terminal result of a leader switch.
	PrepareComplete(epoch uint64, err error)
}

// rpcCall tracks one logical RPC (with retransmissions).
type rpcCall struct {
	id         uint64
	req        *Request
	target     NodeID
	timeout    int64
	attempts   int
	done       bool
	onResponse func(*Response)
}

// Node is one replica of the replication group. All state transitions are
// driven by HandleRequest (replica side) and the flow methods below
// (originator side); the deterministic simulator calls them from a single
// event loop, so Node itself needs no locking.
type Node struct {
	id    NodeID
	ids   []NodeID
	cfg   Config
	store Store
	host  Host

	role       Role
	epoch      uint64
	ready      bool
	leaseUntil int64
	seqClock   uint64

	nextReq uint64
	rpcs    map[uint64]*rpcCall

	writes  map[uint64]*writeFlow
	reads   map[uint64]*readFlow
	prepare *prepareFlow

	events []NodeEvent
}

// NewNode creates a replica backed by store. ids is the sorted list of all
// group member ids (including this node).
func NewNode(id NodeID, store Store, cfg Config, ids []NodeID, host Host) *Node {
	normalized, err := cfg.withDefaults()
	if err != nil {
		panic(fmt.Sprintf("quorum: invalid config: %v", err))
	}
	members := append([]NodeID(nil), ids...)
	sort.Slice(members, func(i, j int) bool { return members[i] < members[j] })
	n := &Node{
		id:     id,
		ids:    members,
		cfg:    normalized,
		store:  store,
		host:   host,
		role:   RoleFollower,
		epoch:  store.PromiseEpoch(),
		rpcs:   make(map[uint64]*rpcCall),
		writes: make(map[uint64]*writeFlow),
		reads:  make(map[uint64]*readFlow),
	}
	for _, rec := range store.All() {
		if rec.Seq > n.seqClock {
			n.seqClock = rec.Seq
		}
	}
	return n
}

// ID returns the replica id.
func (n *Node) ID() NodeID { return n.id }

// Store returns the backing durable store.
func (n *Node) Store() Store { return n.store }

// Config returns the node configuration.
func (n *Node) Config() Config { return n.cfg }

// Role returns the current role.
func (n *Node) Role() Role { return n.role }

// Epoch returns the epoch this node acts under as an originator.
func (n *Node) Epoch() uint64 { return n.epoch }

// PromisedEpoch returns the durable promised_epoch.
func (n *Node) PromisedEpoch() uint64 { return n.store.PromiseEpoch() }

// Ready reports whether leader recovery finished and writes are open.
func (n *Node) Ready() bool { return n.role == RoleLeader && n.ready }

// LeaseUntil returns the lease expiry tick.
func (n *Node) LeaseUntil() int64 { return n.leaseUntil }

// SeqClock returns the current logical sequence clock.
func (n *Node) SeqClock() uint64 { return n.seqClock }

// Events returns a copy of the node's observability events.
func (n *Node) Events() []NodeEvent {
	out := make([]NodeEvent, len(n.events))
	copy(out, n.events)
	return out
}

func (n *Node) emit(typ string, epoch uint64, detail string) {
	var at int64
	if n.host != nil {
		at = n.host.HostNow()
	}
	n.events = append(n.events, NodeEvent{At: at, Type: typ, Node: n.id, Epoch: epoch, Detail: detail})
}

func (n *Node) peers() []NodeID {
	out := make([]NodeID, 0, len(n.ids)-1)
	for _, id := range n.ids {
		if id != n.id {
			out = append(out, id)
		}
	}
	return out
}

// BecomeInitialLeader boots a freshly initialized group with this node as
// the first leader at epoch. It persists the promise and opens writes.
func (n *Node) BecomeInitialLeader(epoch uint64, leaseUntil int64) error {
	if epoch < n.store.PromiseEpoch() {
		return &FenceError{Node: n.id, RequestEpoch: epoch, LatestEpoch: n.store.PromiseEpoch()}
	}
	if err := n.store.SetPromiseEpoch(epoch); err != nil {
		return err
	}
	n.epoch = epoch
	n.role = RoleLeader
	n.ready = true
	n.leaseUntil = leaseUntil
	n.emit("initial-leader", epoch, "bootstrapped initial leader")
	return nil
}

// adoptHigherEpoch records a newer epoch learned from a response and steps
// down if this node believed itself leader.
func (n *Node) adoptHigherEpoch(latest uint64) {
	if err := n.store.SetPromiseEpoch(latest); err == nil {
		n.emit("adopt-higher-epoch", latest, "learned newer epoch from RPC response")
	}
	if latest > n.epoch {
		n.epoch = latest
	}
	if n.role == RoleLeader || n.role == RoleCandidate {
		n.role = RoleFollower
		n.ready = false
		n.emit("step-down", latest, "stepped down after learning newer epoch")
	}
}

// fenceGate implements the mandatory epoch fence. A request whose epoch is
// below the durable promised_epoch is rejected immediately with the latest
// epoch. A request carrying a strictly newer epoch adopts it durably.
// Returns a rejection response, or nil when the request may proceed.
func (n *Node) fenceGate(req *Request) *Response {
	if req.Epoch == 0 {
		return nil
	}
	promised := n.store.PromiseEpoch()
	if req.Epoch < promised {
		n.emit("fence-reject", req.Epoch,
			fmt.Sprintf("rejected %s from %s: epoch %d < promised %d", req.Kind, req.From, req.Epoch, promised))
		return &Response{
			ID:              req.ID,
			Kind:            req.Kind,
			From:            n.id,
			To:              req.From,
			OK:              false,
			RejectedByEpoch: true,
			LatestEpoch:     promised,
			PromiseEpoch:    promised,
			Err:             ErrStaleEpoch.Error(),
		}
	}
	if req.Epoch > promised {
		if err := n.store.SetPromiseEpoch(req.Epoch); err != nil {
			n.emit("persist-error", req.Epoch, err.Error())
			return &Response{
				ID:   req.ID,
				Kind: req.Kind,
				From: n.id,
				To:   req.From,
				OK:   false,
				Err:  err.Error(),
			}
		}
		n.emit("adopt-epoch", req.Epoch, fmt.Sprintf("adopted epoch from %s via %s", req.From, req.Kind))
		wasLeading := n.role == RoleLeader
		if n.epoch < req.Epoch {
			n.epoch = req.Epoch
		}
		if wasLeading {
			n.role = RoleFollower
			n.ready = false
			n.emit("step-down", req.Epoch, "leader stepped down on newer epoch token")
		}
	}
	return nil
}

// HandleRequest is the replica-side RPC entry point. It is pure state
// handling: no network or timers, which makes direct and simulated use
// equally deterministic. now is the logical tick for lease grants.
func (n *Node) HandleRequest(req *Request, now int64) *Response {
	if req == nil {
		return nil
	}
	if reject := n.fenceGate(req); reject != nil {
		return reject
	}
	resp := &Response{
		ID:           req.ID,
		Kind:         req.Kind,
		From:         n.id,
		To:           req.From,
		OK:           true,
		PromiseEpoch: n.store.PromiseEpoch(),
	}

	switch req.Kind {
	case KindPrepare:
		if req.Epoch > n.epoch {
			if n.role == RoleLeader {
				n.role = RoleFollower
				n.ready = false
			}
			n.epoch = req.Epoch
		}
		resp.LeaseUntil = now + n.cfg.LeaseTTL
		resp.Records = n.store.All()
		n.emit("prepare-ack", req.Epoch,
			fmt.Sprintf("promised epoch %d to %s, returning %d records", req.Epoch, req.From, len(resp.Records)))

	case KindAppend:
		rec := req.Record
		if rec == nil {
			resp.OK = false
			resp.Err = "append request carries no record"
			return resp
		}
		if !rec.VerifyCRC() {
			resp.OK = false
			resp.Err = fmt.Sprintf("%s for block %s ver %s", ErrCRC, rec.Block, rec.Ver())
			n.emit("crc-mismatch", rec.Epoch, resp.Err)
			return resp
		}
		if existing, ok := n.store.Get(rec.Block); ok {
			cmp := existing.Ver().Compare(rec.Ver())
			if cmp > 0 {
				current := existing.Copy()
				resp.Record = &current
				n.emit("append-skip-older", rec.Epoch,
					fmt.Sprintf("block=%s incoming=%s stored=%s", rec.Block, rec.Ver(), existing.Ver()))
				return resp
			}
			if cmp == 0 {
				current := existing.Copy()
				resp.Record = &current
				return resp
			}
		}
		if err := n.store.Put(*rec); err != nil {
			resp.OK = false
			resp.Err = err.Error()
			return resp
		}
		current, _ := n.store.Get(rec.Block)
		resp.Record = &current
		n.emit("append-apply", rec.Epoch,
			fmt.Sprintf("block=%s ver=%s crc=%08x", rec.Block, rec.Ver(), rec.CRC32C))

	case KindRead:
		if req.Block == "" {
			resp.OK = false
			resp.Err = "read request carries no block"
			return resp
		}
		if rec, ok := n.store.Get(req.Block); ok {
			copyRec := rec.Copy()
			resp.Record = &copyRec
		}
		n.emit("read-local", req.Epoch, fmt.Sprintf("block=%s", req.Block))

	default:
		resp.OK = false
		resp.Err = fmt.Sprintf("unknown request kind %q", req.Kind)
	}
	return resp
}

// sendRPC registers an RPC, hands it to the host transport and arms the
// retransmission timer.
func (n *Node) sendRPC(req *Request, timeout int64, onResponse func(*Response)) uint64 {
	n.nextReq++
	id := n.nextReq
	req.ID = id
	if req.From == "" {
		req.From = n.id
	}
	call := &rpcCall{
		id:         id,
		req:        req,
		target:     req.To,
		timeout:    timeout,
		onResponse: onResponse,
	}
	n.rpcs[id] = call
	if n.host != nil {
		n.host.SendRequest(req)
		if timeout > 0 {
			n.host.ScheduleTimer(n.host.HostNow()+timeout, n.id, id)
		}
	}
	return id
}

func (n *Node) cancelRPC(id uint64) {
	if call, ok := n.rpcs[id]; ok {
		call.done = true
		delete(n.rpcs, id)
	}
}

func (n *Node) cancelRPCs(ids []uint64) {
	for _, id := range ids {
		n.cancelRPC(id)
	}
}

// OnRPCTimeout retransmits an unanswered RPC. The deterministic loop calls
// this when a timer event fires.
func (n *Node) OnRPCTimeout(id uint64) {
	call, ok := n.rpcs[id]
	if !ok || call.done {
		return
	}
	call.attempts++
	if n.cfg.MaxRPCRetry > 0 && call.attempts > n.cfg.MaxRPCRetry {
		call.done = true
		delete(n.rpcs, id)
		if call.onResponse != nil {
			call.onResponse(nil)
		}
		return
	}
	if n.host != nil {
		n.host.SendRequest(call.req)
		if call.timeout > 0 {
			n.host.ScheduleTimer(n.host.HostNow()+call.timeout, n.id, id)
		}
	}
}

// HandleResponse feeds a delivered response into the originating flow.
func (n *Node) HandleResponse(resp *Response) {
	if resp == nil {
		return
	}
	call, ok := n.rpcs[resp.ID]
	if !ok || call.done {
		return
	}
	call.done = true
	delete(n.rpcs, resp.ID)
	if call.onResponse != nil {
		call.onResponse(resp)
	}
}

// applyIfNewer persists rec only when it is newer than the stored version.
func (n *Node) applyIfNewer(rec Record) {
	existing, ok := n.store.Get(rec.Block)
	if !ok || rec.Ver().Greater(existing.Ver()) {
		_ = n.store.Put(rec.Copy())
	}
}

func maxRecordVersion(records map[NodeID]*Record) (Record, bool) {
	var winner Record
	found := false
	for _, rec := range records {
		if rec == nil {
			continue
		}
		if !found || rec.Ver().Greater(winner.Ver()) {
			winner = *rec
			found = true
		}
	}
	return winner, found
}
