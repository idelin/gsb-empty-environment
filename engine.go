package ownership

import (
	"fmt"
	"sort"
	"sync"
)

// Option configures an Engine.
type Option func(*Engine)

// WithLineageBudget sets the global lineage byte budget. Values <= 0 mean
// unlimited.
func WithLineageBudget(bytes int64) Option {
	return func(e *Engine) { e.lineageBudget = bytes }
}

// WithAutoPlan controls whether FailNode plans reconstruction for recoverable
// lost objects. Planning never executes tasks.
func WithAutoPlan(enabled bool) Option {
	return func(e *Engine) { e.autoPlan = enabled }
}

// Engine is a deterministic, in-process simulation of Ray's distributed object
// ownership, borrowing, directory, and lineage-reconstruction protocols.
type Engine struct {
	mu sync.Mutex

	nodes   map[NodeID]*nodeState
	objects map[ObjectID]*objectState
	tasks   map[TaskID]*taskState

	lineageEntries  map[TaskID]*lineageEntry
	lineageByOutput map[ObjectID]*lineageEntry
	lineageUsed     int64
	lineageBudget   int64

	incoming map[ObjectID][]*nestedLink
	outgoing map[ObjectID][]*nestedLink

	autoPlan bool
	seq      uint64
	nextObj  uint64
}

// NewEngine creates an empty simulation.
func NewEngine(opts ...Option) *Engine {
	e := &Engine{
		nodes:           make(map[NodeID]*nodeState),
		objects:         make(map[ObjectID]*objectState),
		tasks:           make(map[TaskID]*taskState),
		lineageEntries:  make(map[TaskID]*lineageEntry),
		lineageByOutput: make(map[ObjectID]*lineageEntry),
		incoming:        make(map[ObjectID][]*nestedLink),
		outgoing:        make(map[ObjectID][]*nestedLink),
		autoPlan:        true,
	}
	for _, opt := range opts {
		if opt != nil {
			opt(e)
		}
	}
	return e
}

// SetLineageBudget changes the global lineage byte budget. Values <= 0 mean
// unlimited. Existing entries are evicted FIFO until the budget is met.
func (e *Engine) SetLineageBudget(bytes int64) {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.lineageBudget = bytes
	g := &gcQueue{e: e}
	e.enforceBudgetLocked(g)
	g.run()
}

func (e *Engine) nextSeqLocked() uint64 {
	e.seq++
	return e.seq
}

// AddNode registers a live node. capacityBytes <= 0 means unbounded memory.
func (e *Engine) AddNode(id NodeID, capacityBytes int64) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if id == "" {
		return fmt.Errorf("%w: empty node id", ErrInvalidArgument)
	}
	if _, ok := e.nodes[id]; ok {
		return fmt.Errorf("%w: %s", ErrNodeExists, id)
	}
	e.nodes[id] = &nodeState{
		id:       id,
		alive:    true,
		capacity: capacityBytes,
		replicas: make(map[ObjectID]struct{}),
	}
	return nil
}

// NodeInfo returns a snapshot of one node.
func (e *Engine) NodeInfo(id NodeID) (NodeInfo, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	n := e.nodes[id]
	if n == nil {
		return NodeInfo{}, false
	}
	replicas := make([]ObjectID, 0, len(n.replicas))
	for oid := range n.replicas {
		replicas = append(replicas, oid)
	}
	sort.Slice(replicas, func(i, j int) bool { return replicas[i] < replicas[j] })
	return NodeInfo{
		ID:       n.id,
		Alive:    n.alive,
		Capacity: n.capacity,
		Used:     n.used,
		Replicas: replicas,
	}, true
}

// LiveNodes returns the sorted ids of all live nodes.
func (e *Engine) LiveNodes() []NodeID {
	e.mu.Lock()
	defer e.mu.Unlock()
	out := make([]NodeID, 0, len(e.nodes))
	for id, n := range e.nodes {
		if n.alive {
			out = append(out, id)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// CreateObject allocates an object with an automatically generated id.
func (e *Engine) CreateObject(owner NodeID, size int64) (ObjectID, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	n := e.nodes[owner]
	if n == nil {
		return "", fmt.Errorf("%w: %s", ErrNodeNotFound, owner)
	}
	if !n.alive {
		return "", fmt.Errorf("%w: %s", ErrNodeDead, owner)
	}
	for {
		e.nextObj++
		id := ObjectID(fmt.Sprintf("obj-%d", e.nextObj))
		if _, exists := e.objects[id]; exists {
			continue
		}
		if err := e.createObjectLocked(owner, id, size); err != nil {
			return "", err
		}
		return id, nil
	}
}

// CreateObjectWithID allocates an object with an explicit id.
func (e *Engine) CreateObjectWithID(owner NodeID, id ObjectID, size int64) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.createObjectLocked(owner, id, size)
}

func (e *Engine) createObjectLocked(owner NodeID, id ObjectID, size int64) error {
	if id == "" {
		return fmt.Errorf("%w: empty object id", ErrInvalidArgument)
	}
	if size < 0 {
		return fmt.Errorf("%w: negative object size", ErrInvalidArgument)
	}
	n := e.nodes[owner]
	if n == nil {
		return fmt.Errorf("%w: %s", ErrNodeNotFound, owner)
	}
	if !n.alive {
		return fmt.Errorf("%w: %s", ErrNodeDead, owner)
	}
	if _, ok := e.objects[id]; ok {
		return fmt.Errorf("%w: %s", ErrDuplicateObject, id)
	}
	e.objects[id] = &objectState{
		id:            id,
		owner:         owner,
		size:          size,
		alive:         true,
		locations:     make(map[NodeID]*replicaState),
		local:         make(map[uint64]*LocalRef),
		borrows:       make(map[uint64]*BorrowToken),
		nestedBy:      make(map[ObjectID]int),
		nestedTargets: make(map[ObjectID]int),
		seq:           e.nextSeqLocked(),
	}
	return nil
}

// PutReplica records a materialized replica of obj on node. When the node's
// memory budget would be exceeded the replica is marked spilled and consumes no
// resident memory.
func (e *Engine) PutReplica(obj ObjectID, node NodeID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	ob := e.objects[obj]
	if ob == nil {
		return fmt.Errorf("%w: %s", ErrObjectNotFound, obj)
	}
	if !ob.alive {
		return fmt.Errorf("%w: %s", ErrObjectCollected, obj)
	}
	if ob.ownerDied {
		return &OwnerDiedError{Object: obj, Owner: ob.owner, Detail: "cannot materialize replica"}
	}
	n := e.nodes[node]
	if n == nil {
		return fmt.Errorf("%w: %s", ErrNodeNotFound, node)
	}
	if !n.alive {
		return fmt.Errorf("%w: %s", ErrNodeDead, node)
	}
	return e.putReplicaLocked(ob, n)
}

func (e *Engine) putReplicaLocked(ob *objectState, n *nodeState) error {
	if ob == nil || n == nil {
		return fmt.Errorf("%w: nil replica target", ErrInvalidArgument)
	}
	if !ob.alive {
		return fmt.Errorf("%w: %s", ErrObjectCollected, ob.id)
	}
	if ob.ownerDied {
		return &OwnerDiedError{Object: ob.id, Owner: ob.owner, Detail: "cannot materialize replica"}
	}
	if !n.alive {
		return fmt.Errorf("%w: %s", ErrNodeDead, n.id)
	}
	node := n.id
	if _, ok := ob.locations[node]; ok {
		return nil
	}
	spilled := n.capacity > 0 && n.used+ob.size > n.capacity
	rep := &replicaState{node: node, size: ob.size, spilled: spilled}
	ob.locations[node] = rep
	n.replicas[ob.id] = struct{}{}
	if !spilled {
		n.used += ob.size
	}
	if spilled {
		ob.spilled = true
	}
	ob.lost = false
	ob.pendingErr = nil
	return nil
}

// RemoveReplica removes a replica from a node. Removing the last replica marks
// the object lost.
func (e *Engine) RemoveReplica(obj ObjectID, node NodeID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	ob := e.objects[obj]
	if ob == nil {
		return fmt.Errorf("%w: %s", ErrObjectNotFound, obj)
	}
	n := e.nodes[node]
	if n == nil {
		return fmt.Errorf("%w: %s", ErrNodeNotFound, node)
	}
	e.removeReplicaLocked(ob, n, true)
	return nil
}

// SpillObject moves every resident replica of obj to spill storage, freeing
// node memory while keeping the object directory locations intact.
func (e *Engine) SpillObject(obj ObjectID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	ob := e.objects[obj]
	if ob == nil {
		return fmt.Errorf("%w: %s", ErrObjectNotFound, obj)
	}
	for _, rep := range ob.locations {
		if !rep.spilled {
			rep.spilled = true
			if n := e.nodes[rep.node]; n != nil {
				n.used -= rep.size
				if n.used < 0 {
					n.used = 0
				}
			}
		}
	}
	ob.spilled = anySpilledReplica(ob.locations)
	return nil
}

// Locations returns the sorted nodes holding replicas of obj.
func (e *Engine) Locations(obj ObjectID) []NodeID {
	e.mu.Lock()
	defer e.mu.Unlock()
	ob := e.objects[obj]
	if ob == nil {
		return nil
	}
	return sortedLocations(ob)
}

func sortedLocations(ob *objectState) []NodeID {
	out := make([]NodeID, 0, len(ob.locations))
	for id := range ob.locations {
		out = append(out, id)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// LoseReplicas removes all replicas of obj without failing any node. It is
// useful for simulating storage loss independently of node liveness.
func (e *Engine) LoseReplicas(obj ObjectID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	ob := e.objects[obj]
	if ob == nil {
		return fmt.Errorf("%w: %s", ErrObjectNotFound, obj)
	}
	if !ob.alive {
		return fmt.Errorf("%w: %s", ErrObjectCollected, obj)
	}
	if ob.ownerDied {
		return &OwnerDiedError{Object: obj, Owner: ob.owner, Detail: "replicas are already unusable"}
	}
	e.removeAllReplicasLocked(ob, false)
	ob.lost = true
	return nil
}

// AcquireLocal adds a local reference to obj. holder is informational and lets
// node failure release references held by that node.
func (e *Engine) AcquireLocal(obj ObjectID, holder NodeID) (*LocalRef, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	ob := e.objects[obj]
	if ob == nil {
		return nil, fmt.Errorf("%w: %s", ErrObjectNotFound, obj)
	}
	if !ob.alive {
		return nil, fmt.Errorf("%w: %s", ErrObjectCollected, obj)
	}
	if ob.ownerDied {
		return nil, &OwnerDiedError{Object: obj, Owner: ob.owner, Detail: "cannot acquire local ref"}
	}
	if ob.lost && ob.pendingErr != nil {
		return nil, ob.pendingErr
	}
	ref := &LocalRef{Object: obj, Holder: holder, id: e.nextSeqLocked(), active: true}
	ob.local[ref.id] = ref
	ob.refs.add(RefLocal, 1)
	return ref, nil
}

// ReleaseLocal drops one local reference and runs zero-ref GC.
func (e *Engine) ReleaseLocal(ref *LocalRef) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	g := &gcQueue{e: e}
	err := e.releaseLocalLocked(ref, g)
	g.run()
	return err
}

func (e *Engine) releaseLocalLocked(ref *LocalRef, g *gcQueue) error {
	if ref == nil || !ref.active {
		return ErrDoubleRelease
	}
	ref.active = false
	ob := e.objects[ref.Object]
	if ob == nil || !ob.alive {
		return nil
	}
	delete(ob.local, ref.id)
	e.decRefLocked(ob, RefLocal, g)
	return nil
}

// Borrow hands a remote reference to borrower and increments the owner's
// Borrowed count.
func (e *Engine) Borrow(obj ObjectID, borrower NodeID) (*BorrowToken, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	ob := e.objects[obj]
	if ob == nil {
		return nil, fmt.Errorf("%w: %s", ErrObjectNotFound, obj)
	}
	if !ob.alive {
		return nil, fmt.Errorf("%w: %s", ErrObjectCollected, obj)
	}
	if ob.ownerDied {
		return nil, &OwnerDiedError{Object: obj, Owner: ob.owner, Detail: "cannot borrow"}
	}
	if ob.lost {
		if ob.pendingErr != nil {
			return nil, ob.pendingErr
		}
		return nil, &ObjectLostError{Object: obj, Cause: LossNoReplicas, Detail: "no live replica"}
	}
	n := e.nodes[borrower]
	if n == nil {
		return nil, fmt.Errorf("%w: %s", ErrNodeNotFound, borrower)
	}
	if !n.alive {
		return nil, fmt.Errorf("%w: %s", ErrNodeDead, borrower)
	}
	token := &BorrowToken{
		Object:   obj,
		Owner:    ob.owner,
		Borrower: borrower,
		id:       e.nextSeqLocked(),
		active:   true,
	}
	ob.borrows[token.id] = token
	ob.refs.add(RefBorrowed, 1)
	return token, nil
}

// ForwardBorrow transfers an outstanding borrow to another borrower without
// changing the owner's Borrowed count.
func (e *Engine) ForwardBorrow(token *BorrowToken, borrower NodeID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if token == nil {
		return ErrDoubleRelease
	}
	if token.nested {
		return ErrNestedBorrow
	}
	if !token.active {
		return ErrDoubleRelease
	}
	n := e.nodes[borrower]
	if n == nil {
		return fmt.Errorf("%w: %s", ErrNodeNotFound, borrower)
	}
	if !n.alive {
		return fmt.Errorf("%w: %s", ErrNodeDead, borrower)
	}
	token.Borrower = borrower
	return nil
}

// ReturnBorrow releases a remote borrow. Returning a borrow that has become a
// nested ref is an error: the carrier owns that reference now.
func (e *Engine) ReturnBorrow(token *BorrowToken) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if token == nil {
		return ErrDoubleRelease
	}
	if token.nested {
		return ErrNestedBorrow
	}
	if !token.active {
		return ErrDoubleRelease
	}
	token.active = false
	ob := e.objects[token.Object]
	if ob == nil || !ob.alive {
		return nil
	}
	delete(ob.borrows, token.id)
	g := &gcQueue{e: e}
	e.decRefLocked(ob, RefBorrowed, g)
	g.run()
	return nil
}

// NestBorrow converts a borrow held by B into a Nested reference from an object
// carrier that B owns. The borrow's ContainedIn chain records the carrier
// chain. X stays alive until every carrier is released.
func (e *Engine) NestBorrow(token *BorrowToken, carrier ObjectID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if token == nil || !token.active {
		return ErrDoubleRelease
	}
	if token.nested {
		return ErrNestedBorrow
	}
	ob := e.objects[token.Object]
	if ob == nil || !ob.alive {
		return fmt.Errorf("%w: %s", ErrObjectCollected, token.Object)
	}
	if ob.ownerDied {
		return &OwnerDiedError{Object: ob.id, Owner: ob.owner, Detail: "cannot nest"}
	}
	carrierObj := e.objects[carrier]
	if carrierObj == nil || !carrierObj.alive {
		return fmt.Errorf("%w: %s", ErrObjectNotFound, carrier)
	}
	if carrierObj.ownerDied {
		return &OwnerDiedError{Object: carrier, Owner: carrierObj.owner, Detail: "carrier owner died"}
	}
	if carrierObj.owner != token.Borrower {
		return fmt.Errorf("%w: borrower %s, carrier owner %s", ErrNotCarrierOwner, token.Borrower, carrierObj.owner)
	}
	seen := map[ObjectID]bool{}
	if carrier == token.Object || e.isContainedInLocked(carrier, token.Object, seen) {
		return fmt.Errorf("%w: %s -> %s", ErrContainmentCycle, token.Object, carrier)
	}

	token.active = false
	token.nested = true
	delete(ob.borrows, token.id)
	ob.refs.add(RefBorrowed, -1)
	ob.refs.add(RefNested, 1)
	ob.nestedBy[carrier]++
	carrierObj.nestedTargets[token.Object]++

	link := &nestedLink{
		id:           e.nextSeqLocked(),
		object:       token.Object,
		carrier:      carrier,
		carrierOwner: carrierObj.owner,
		borrower:     token.Borrower,
	}
	e.incoming[token.Object] = append(e.incoming[token.Object], link)
	e.outgoing[carrier] = append(e.outgoing[carrier], link)
	token.ContainedIn = e.buildContainmentLocked(token.Object, map[ObjectID]bool{})
	return nil
}

// ReleaseCarrier releases every nested reference embedded in carrier, as when
// the carrier object's contents are destroyed. It cascades through carriers
// whose refcounts reach zero.
func (e *Engine) ReleaseCarrier(carrier ObjectID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	ob := e.objects[carrier]
	if ob == nil {
		return fmt.Errorf("%w: %s", ErrObjectNotFound, carrier)
	}
	g := &gcQueue{e: e}
	e.releaseOutgoingNestedLocked(ob, g)
	g.run()
	return nil
}

func (e *Engine) releaseOutgoingNestedLocked(carrier *objectState, g *gcQueue) {
	if carrier == nil {
		return
	}
	links := e.outgoing[carrier.id]
	if len(links) == 0 {
		carrier.nestedTargets = make(map[ObjectID]int)
		return
	}
	delete(e.outgoing, carrier.id)
	for _, link := range links {
		e.removeIncomingLinkLocked(link)
		if carrier.nestedTargets != nil {
			carrier.nestedTargets[link.object]--
			if carrier.nestedTargets[link.object] <= 0 {
				delete(carrier.nestedTargets, link.object)
			}
		}
		target := e.objects[link.object]
		if target != nil && target.alive {
			if target.nestedBy != nil {
				target.nestedBy[link.carrier]--
				if target.nestedBy[link.carrier] <= 0 {
					delete(target.nestedBy, link.carrier)
				}
			}
			e.decRefLocked(target, RefNested, g)
		}
	}
}

func (e *Engine) removeIncomingLinkLocked(link *nestedLink) {
	if link == nil {
		return
	}
	links := e.incoming[link.object]
	for i, candidate := range links {
		if candidate.id == link.id {
			links = append(links[:i], links[i+1:]...)
			break
		}
	}
	if len(links) == 0 {
		delete(e.incoming, link.object)
	} else {
		e.incoming[link.object] = links
	}
}

func (e *Engine) removeAllNestedLocked(ob *objectState, g *gcQueue) {
	if ob == nil {
		return
	}
	e.releaseOutgoingNestedLocked(ob, g)
	for _, link := range append([]*nestedLink(nil), e.incoming[ob.id]...) {
		carrier := e.objects[link.carrier]
		if carrier != nil {
			out := e.outgoing[carrier.id]
			for i, candidate := range out {
				if candidate.id == link.id {
					out = append(out[:i], out[i+1:]...)
					break
				}
			}
			if len(out) == 0 {
				delete(e.outgoing, carrier.id)
			} else {
				e.outgoing[carrier.id] = out
			}
			if carrier.nestedTargets != nil {
				carrier.nestedTargets[ob.id]--
				if carrier.nestedTargets[ob.id] <= 0 {
					delete(carrier.nestedTargets, ob.id)
				}
			}
		}
	}
	delete(e.incoming, ob.id)
	ob.nestedBy = make(map[ObjectID]int)
	if ob.refs.Nested > 0 {
		ob.refs.Nested = 0
	}
}

func (e *Engine) isContainedInLocked(start, target ObjectID, seen map[ObjectID]bool) bool {
	if start == target {
		return true
	}
	if seen[start] {
		return false
	}
	seen[start] = true
	for _, link := range e.incoming[start] {
		if link.carrier == target || e.isContainedInLocked(link.carrier, target, seen) {
			return true
		}
	}
	return false
}

func (e *Engine) maxContainmentDepthLocked(obj ObjectID, seen map[ObjectID]bool) int {
	if seen[obj] {
		return 0
	}
	seen[obj] = true
	defer delete(seen, obj)
	max := 0
	for _, link := range e.incoming[obj] {
		depth := 1 + e.maxContainmentDepthLocked(link.carrier, seen)
		if depth > max {
			max = depth
		}
	}
	return max
}

func (e *Engine) buildContainmentLocked(obj ObjectID, seen map[ObjectID]bool) *ContainedInOwned {
	if seen[obj] {
		return nil
	}
	seen[obj] = true
	var best *nestedLink
	bestDepth := -1
	for _, link := range e.incoming[obj] {
		depth := 1 + e.maxContainmentDepthLocked(link.carrier, map[ObjectID]bool{})
		if best == nil || depth > bestDepth || (depth == bestDepth && link.id < best.id) {
			best = link
			bestDepth = depth
		}
	}
	if best == nil {
		return nil
	}
	next := e.buildContainmentLocked(best.carrier, seen)
	depth := 1
	if next != nil {
		depth += next.Depth
	}
	return &ContainedInOwned{
		Object:       best.object,
		Carrier:      best.carrier,
		CarrierOwner: best.carrierOwner,
		Depth:        depth,
		Next:         next,
	}
}

// ContainmentChain returns the deepest current ContainedInOwned chain for obj.
func (e *Engine) ContainmentChain(obj ObjectID) []ContainedInOwned {
	e.mu.Lock()
	defer e.mu.Unlock()
	head := e.buildContainmentLocked(obj, map[ObjectID]bool{})
	var out []ContainedInOwned
	for node := head; node != nil; node = node.Next {
		out = append(out, *node)
	}
	return out
}

// RefCounts returns the owner-side reference counts of obj.
func (e *Engine) RefCounts(obj ObjectID) (RefCounts, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	ob := e.objects[obj]
	if ob == nil {
		return RefCounts{}, false
	}
	return ob.refs, true
}

// ObjectInfo returns a snapshot of an object, including whether it is
// recomputable from retained lineage.
func (e *Engine) ObjectInfo(obj ObjectID) (ObjectInfo, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	ob := e.objects[obj]
	if ob == nil {
		return ObjectInfo{}, false
	}
	borrowers := make([]NodeID, 0, len(ob.borrows))
	seen := map[NodeID]bool{}
	for _, token := range ob.borrows {
		if token.active && !seen[token.Borrower] {
			seen[token.Borrower] = true
			borrowers = append(borrowers, token.Borrower)
		}
	}
	sort.Slice(borrowers, func(i, j int) bool { return borrowers[i] < borrowers[j] })
	return ObjectInfo{
		ID:             ob.id,
		Owner:          ob.owner,
		Size:           ob.size,
		Refs:           ob.refs,
		Alive:          ob.alive,
		Collected:      ob.collected,
		Lost:           ob.lost,
		OwnerDied:      ob.ownerDied,
		Pending:        ob.pending,
		Spilled:        ob.spilled,
		LineageTrimmed: ob.lineageTrimmed,
		LineageError:   ob.lineageErr,
		Recomputable:   e.isRecomputableLocked(ob),
		Locations:      sortedLocations(ob),
		Borrowers:      borrowers,
		PendingError:   ob.pendingErr,
	}, true
}

func (e *Engine) isRecomputableLocked(ob *objectState) bool {
	if ob == nil || !ob.alive || ob.ownerDied || ob.entry == nil || !ob.entry.active {
		return false
	}
	if !ob.entry.spec.Deterministic {
		return false
	}
	t := ob.entry.task
	if t != nil && t.spec.MaxRetries >= 0 && t.retries >= t.spec.MaxRetries {
		return false
	}
	return true
}

// LineageUsage returns the number of bytes currently charged to the lineage
// budget.
func (e *Engine) LineageUsage() int64 {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.lineageUsed
}

// LineageBudget returns the configured budget. Zero or a negative value means
// unlimited.
func (e *Engine) LineageBudget() int64 {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.lineageBudget
}

// PinLineage marks the lineage entry that produces obj as essential so FIFO
// eviction skips it.
func (e *Engine) PinLineage(obj ObjectID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	entry := e.lineageByOutput[obj]
	if entry == nil || !entry.active {
		return fmt.Errorf("%w: %s", ErrNoLineage, obj)
	}
	entry.pinned++
	return nil
}

// UnpinLineage reverses PinLineage.
func (e *Engine) UnpinLineage(obj ObjectID) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	entry := e.lineageByOutput[obj]
	if entry == nil || !entry.active {
		return fmt.Errorf("%w: %s", ErrNoLineage, obj)
	}
	if entry.pinned > 0 {
		entry.pinned--
	}
	return nil
}

// IsAlive reports whether obj has not been garbage collected.
func (e *Engine) IsAlive(obj ObjectID) bool {
	e.mu.Lock()
	defer e.mu.Unlock()
	ob := e.objects[obj]
	return ob != nil && ob.alive
}
