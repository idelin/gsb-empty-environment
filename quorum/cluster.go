package quorum

import (
	"container/heap"
	"fmt"
	"sort"
)

// DefaultMaxSteps bounds a single pump to guard against unexpected livelock
// in tests; deterministic scenarios always finish well below it.
const DefaultMaxSteps = 500_000

const (
	eventPacket uint8 = iota
	eventTimer
)

type simEvent struct {
	at    int64
	order uint64
	kind  uint8
	pkt   *Packet
	node  NodeID
	rpcID uint64
	index int
}

type eventHeap []*simEvent

func (h eventHeap) Len() int { return len(h) }
func (h eventHeap) Less(i, j int) bool {
	if h[i].at != h[j].at {
		return h[i].at < h[j].at
	}
	return h[i].order < h[j].order
}
func (h eventHeap) Swap(i, j int) {
	h[i], h[j] = h[j], h[i]
	h[i].index = i
	h[j].index = j
}
func (h *eventHeap) Push(x any) {
	ev := x.(*simEvent)
	ev.index = len(*h)
	*h = append(*h, ev)
}
func (h *eventHeap) Pop() any {
	old := *h
	n := len(old)
	ev := old[n-1]
	old[n-1] = nil
	*h = old[:n-1]
	return ev
}

// ClientOp is a recorded client operation with real-time interval metadata
// used by the linearizability checker.
type ClientOp struct {
	ID          uint64
	Kind        string // "write" or "read"
	Leader      NodeID
	Block       BlockID
	Value       []byte
	InvokeAt    int64
	InvokeSeq   uint64
	CompleteAt  int64
	CompleteSeq uint64
	Ok          bool
	Err         string
	Version     Version
	Repair      bool
}

type prepState struct {
	epoch uint64
	done  bool
	err   error
}

// Cluster is the deterministic simulation harness: it owns the replicas,
// the fault-injecting transport and the single-threaded event loop. It
// also implements Host for every Node.
type Cluster struct {
	cfg       Config
	policy    FaultPolicy
	transport *FaultTransport

	ids    []NodeID
	nodes  map[NodeID]*Node
	stores map[NodeID]Store

	queue    eventHeap
	orderSeq uint64

	now      int64
	histSeq  uint64
	nextOpID uint64
	steps    int

	ops     map[uint64]*ClientOp
	results map[uint64]OpResult
	preps   map[uint64]*prepState

	trace []string
}

// NewCluster creates an N-replica cluster with fresh MemoryStores and the
// given fault policy (pass FaultPolicy{} for a perfect network).
func NewCluster(n int, policy FaultPolicy) *Cluster {
	cfg, err := DefaultConfig(n).withDefaults()
	if err != nil {
		panic(err)
	}
	ids := make([]NodeID, n)
	for i := range ids {
		ids[i] = NodeID(fmt.Sprintf("n%d", i))
	}
	return newCluster(cfg, policy, ids, nil)
}

// NewClusterWithStores creates a cluster using caller-provided durable
// stores keyed by node id (e.g. FileStore instances). Node ids are the
// sorted map keys.
func NewClusterWithStores(cfg Config, policy FaultPolicy, stores map[NodeID]Store) *Cluster {
	ids := make([]NodeID, 0, len(stores))
	for id := range stores {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	return newCluster(cfg, policy, ids, stores)
}

func newCluster(cfg Config, policy FaultPolicy, ids []NodeID, stores map[NodeID]Store) *Cluster {
	cfg, _ = cfg.withDefaults()
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	c := &Cluster{
		cfg:     cfg,
		policy:  policy,
		ids:     append([]NodeID(nil), ids...),
		nodes:   make(map[NodeID]*Node, len(ids)),
		stores:  make(map[NodeID]Store, len(ids)),
		ops:     make(map[uint64]*ClientOp),
		results: make(map[uint64]OpResult),
		preps:   make(map[uint64]*prepState),
	}
	c.transport = newFaultTransport(policy, c.schedulePacket)
	for _, id := range c.ids {
		store := stores[id]
		if store == nil {
			store = NewMemoryStore()
		}
		c.stores[id] = store
		c.nodes[id] = NewNode(id, store, cfg, c.ids, c)
	}
	return c
}

// Config returns the effective configuration.
func (c *Cluster) Config() Config { return c.cfg }

// Now returns the current logical clock tick.
func (c *Cluster) Now() int64 { return c.now }

// AdvanceClock moves the logical clock forward without processing events.
// It is intended for lease-expiry scenarios on an idle cluster; normal
// simulation time advances through event delivery.
func (c *Cluster) AdvanceClock(delta int64) {
	c.now += delta
}

// Steps returns the number of events processed so far.
func (c *Cluster) Steps() int { return c.steps }

// PendingEvents returns the number of events still queued.
func (c *Cluster) PendingEvents() int { return c.queue.Len() }

// NodeIDs returns the sorted member ids.
func (c *Cluster) NodeIDs() []NodeID { return append([]NodeID(nil), c.ids...) }

// Node returns the replica with the given id.
func (c *Cluster) Node(id NodeID) *Node { return c.nodes[id] }

// Store returns the durable store of a replica.
func (c *Cluster) Store(id NodeID) Store { return c.stores[id] }

// DroppedPackets reports how many packets the transport dropped.
func (c *Cluster) DroppedPackets() int64 { return c.transport.Dropped }

// HeldPackets reports how many packets are parked by HoldIf.
func (c *Cluster) HeldPackets() int { return c.transport.HeldCount() }

// TraceLines returns the deterministic event trace collected so far.
func (c *Cluster) TraceLines() []string { return append([]string(nil), c.trace...) }

func (c *Cluster) tracef(format string, args ...any) {
	c.trace = append(c.trace, fmt.Sprintf("[t=%d] %s", c.now, fmt.Sprintf(format, args...)))
}

func (c *Cluster) allocOrder() uint64 {
	c.orderSeq++
	return c.orderSeq
}

func (c *Cluster) allocHist() uint64 {
	c.histSeq++
	return c.histSeq
}

func (c *Cluster) pushEvent(ev *simEvent) {
	ev.order = c.allocOrder()
	heap.Push(&c.queue, ev)
}

func (c *Cluster) schedulePacket(at int64, p *Packet) {
	c.pushEvent(&simEvent{at: at, kind: eventPacket, pkt: p})
}

// HostNow implements Host.
func (c *Cluster) HostNow() int64 { return c.now }

// SendRequest implements Host.
func (c *Cluster) SendRequest(req *Request) {
	pkt := &Packet{
		Seq:    c.allocOrder(),
		From:   req.From,
		To:     req.To,
		Req:    req,
		BornAt: c.now,
	}
	c.transport.Send(pkt)
}

// ScheduleTimer implements Host.
func (c *Cluster) ScheduleTimer(at int64, node NodeID, rpcID uint64) {
	c.pushEvent(&simEvent{at: at, kind: eventTimer, node: node, rpcID: rpcID})
}

// ClientOpComplete implements Host.
func (c *Cluster) ClientOpComplete(opID uint64, res OpResult) {
	if rec := c.ops[opID]; rec != nil {
		rec.CompleteAt = c.now
		rec.CompleteSeq = c.allocHist()
		rec.Ok = res.Ok
		rec.Version = res.Version
		rec.Repair = res.Repaired
		if res.Ok {
			rec.Value = append([]byte(nil), res.Data...)
		}
		if res.Err != nil {
			rec.Err = res.Err.Error()
		}
	}
	c.results[opID] = res
	c.tracef("client op %d complete ok=%v", opID, res.Ok)
}

// PrepareComplete implements Host.
func (c *Cluster) PrepareComplete(epoch uint64, err error) {
	st := c.preps[epoch]
	if st == nil {
		st = &prepState{epoch: epoch}
		c.preps[epoch] = st
	}
	st.done = true
	st.err = err
	c.tracef("prepare epoch=%d complete err=%v", epoch, err)
}

// BootstrapLeader makes id the initial leader at epoch without running
// Prepare (used to seed a healthy cluster).
func (c *Cluster) BootstrapLeader(id NodeID, epoch uint64) error {
	return c.nodes[id].BecomeInitialLeader(epoch, c.now+c.cfg.LeaseTTL)
}

// Failover starts Prepare(newEpoch) on newLeader. The caller pumps the
// event loop until WaitPrepare returns.
func (c *Cluster) Failover(newLeader NodeID, epoch uint64) error {
	n, ok := c.nodes[newLeader]
	if !ok {
		return fmt.Errorf("%w: %s", ErrUnknownNode, newLeader)
	}
	c.preps[epoch] = &prepState{epoch: epoch}
	n.StartPrepare(epoch)
	return nil
}

// WaitPrepare pumps until the Prepare for epoch terminates or maxSteps
// events are processed.
func (c *Cluster) WaitPrepare(epoch uint64, maxSteps int) bool {
	return c.RunUntil(func() bool {
		st := c.preps[epoch]
		return st != nil && st.done
	}, maxSteps)
}

// PrepareErr returns the terminal error of a Prepare, if any.
func (c *Cluster) PrepareErr(epoch uint64) error {
	if st := c.preps[epoch]; st != nil {
		return st.err
	}
	return nil
}

// LeaderReady reports whether id is an active, recovered leader.
func (c *Cluster) LeaderReady(id NodeID) bool {
	n := c.nodes[id]
	return n != nil && n.Ready()
}

// SubmitWrite enqueues a client write against leader and returns the op id.
// The operation runs as the event loop is pumped.
func (c *Cluster) SubmitWrite(leader NodeID, block BlockID, data []byte) uint64 {
	id := c.nextOpID + 1
	c.nextOpID = id
	rec := &ClientOp{
		ID:        id,
		Kind:      "write",
		Leader:    leader,
		Block:     block,
		Value:     append([]byte(nil), data...),
		InvokeAt:  c.now,
		InvokeSeq: c.allocHist(),
	}
	c.ops[id] = rec
	if n := c.nodes[leader]; n != nil {
		n.StartClientWrite(id, block, data)
	} else {
		c.ClientOpComplete(id, OpResult{OpID: id, Ok: false, Err: fmt.Errorf("%w: %s", ErrUnknownNode, leader)})
	}
	return id
}

// SubmitRead enqueues a client quorum read against leader.
func (c *Cluster) SubmitRead(leader NodeID, block BlockID) uint64 {
	id := c.nextOpID + 1
	c.nextOpID = id
	rec := &ClientOp{
		ID:        id,
		Kind:      "read",
		Leader:    leader,
		Block:     block,
		InvokeAt:  c.now,
		InvokeSeq: c.allocHist(),
	}
	c.ops[id] = rec
	if n := c.nodes[leader]; n != nil {
		n.StartClientRead(id, block)
	} else {
		c.ClientOpComplete(id, OpResult{OpID: id, Ok: false, Err: fmt.Errorf("%w: %s", ErrUnknownNode, leader)})
	}
	return id
}

// WaitOp pumps until opID reaches a terminal result.
func (c *Cluster) WaitOp(opID uint64, maxSteps int) bool {
	return c.RunUntil(func() bool {
		_, ok := c.results[opID]
		return ok
	}, maxSteps)
}

// WaitOps pumps until all ids have results.
func (c *Cluster) WaitOps(ids []uint64, maxSteps int) bool {
	return c.RunUntil(func() bool {
		for _, id := range ids {
			if _, ok := c.results[id]; !ok {
				return false
			}
		}
		return true
	}, maxSteps)
}

// Result returns the terminal operation result.
func (c *Cluster) Result(opID uint64) (OpResult, bool) {
	res, ok := c.results[opID]
	return res, ok
}

// Op returns the recorded client operation.
func (c *Cluster) Op(opID uint64) *ClientOp { return c.ops[opID] }

// Write is a synchronous convenience: submit and pump to completion.
func (c *Cluster) Write(leader NodeID, block BlockID, data []byte) OpResult {
	id := c.SubmitWrite(leader, block, data)
	c.WaitOp(id, DefaultMaxSteps)
	return c.results[id]
}

// Read is a synchronous convenience: submit and pump to completion.
func (c *Cluster) Read(leader NodeID, block BlockID) OpResult {
	id := c.SubmitRead(leader, block)
	c.WaitOp(id, DefaultMaxSteps)
	return c.results[id]
}

// Step processes one next event. Returns false when the queue is empty.
func (c *Cluster) Step() bool {
	if c.queue.Len() == 0 {
		return false
	}
	ev := heap.Pop(&c.queue).(*simEvent)
	c.now = ev.at
	c.steps++
	switch ev.kind {
	case eventPacket:
		c.deliverPacket(ev.pkt)
	case eventTimer:
		if n := c.nodes[ev.node]; n != nil {
			n.OnRPCTimeout(ev.rpcID)
		}
	}
	return true
}

// RunIdle processes events until the queue drains or maxSteps events pass.
func (c *Cluster) RunIdle(maxSteps int) int {
	processed := 0
	for processed < maxSteps && c.Step() {
		processed++
	}
	return processed
}

// RunUntil pumps events until pred returns true or maxSteps events pass.
func (c *Cluster) RunUntil(pred func() bool, maxSteps int) bool {
	processed := 0
	for processed < maxSteps {
		if pred() {
			return true
		}
		if !c.Step() {
			return pred()
		}
		processed++
	}
	return pred()
}

func (c *Cluster) deliverPacket(pkt *Packet) {
	if pkt == nil {
		return
	}
	if pkt.Req != nil {
		n := c.nodes[pkt.To]
		if n == nil {
			c.tracef("drop packet to unknown node %s", pkt.To)
			return
		}
		c.tracef("deliver %s to %s at t=%d", pkt.Req, pkt.To, c.now)
		resp := n.HandleRequest(pkt.Req, c.now)
		if resp == nil {
			return
		}
		resp.ID = pkt.Req.ID
		reply := &Packet{
			Seq:    c.allocOrder(),
			From:   pkt.To,
			To:     pkt.From,
			Resp:   resp,
			BornAt: c.now,
		}
		c.transport.Send(reply)
		return
	}
	if pkt.Resp != nil {
		n := c.nodes[pkt.To]
		if n == nil {
			return
		}
		c.tracef("deliver response %s to %s at t=%d", pkt.Resp, pkt.To, c.now)
		n.HandleResponse(pkt.Resp)
	}
}

// SetPolicy replaces the active fault policy (also updates the transport).
func (c *Cluster) SetPolicy(policy FaultPolicy) {
	c.policy = policy
	c.transport.SetPolicy(policy)
}

// SetPartition installs a directed partition predicate. Packets matching it
// are dropped at send time.
func (c *Cluster) SetPartition(fn func(from, to NodeID) bool) {
	c.policy.Partition = fn
	c.transport.SetPolicy(c.policy)
}

// PartitionIsolate isolates id from every other node in both directions.
func (c *Cluster) PartitionIsolate(id NodeID) {
	c.SetPartition(func(a, b NodeID) bool {
		return (a == id && b != id) || (b == id && a != id)
	})
}

// Heal removes any partition predicate.
func (c *Cluster) Heal() { c.SetPartition(nil) }

// ReleaseHeld releases packets parked by HoldIf for immediate delivery.
func (c *Cluster) ReleaseHeld() int {
	return len(c.transport.ReleaseHeld(c.now))
}

// Restart simulates a replica restart: a fresh Node is created over the same
// durable Store (promised_epoch and records survive), while volatile
// leadership and in-flight RPC state are lost.
func (c *Cluster) Restart(id NodeID) {
	c.tracef("restart replica %s (durable store retained)", id)
	c.nodes[id] = NewNode(id, c.stores[id], c.cfg, c.ids, c)
}

// AllRecords returns each replica's persisted records for a block.
func (c *Cluster) AllRecords(block BlockID) map[NodeID][]Record {
	out := make(map[NodeID][]Record, len(c.ids))
	for _, id := range c.ids {
		out[id] = c.stores[id].All()
	}
	return out
}

// BlockRecords returns the record each replica holds for block (or nil).
func (c *Cluster) BlockRecords(block BlockID) map[NodeID]*Record {
	out := make(map[NodeID]*Record, len(c.ids))
	for _, id := range c.ids {
		if rec, ok := c.stores[id].Get(block); ok {
			copyRec := rec.Copy()
			out[id] = &copyRec
		}
	}
	return out
}
