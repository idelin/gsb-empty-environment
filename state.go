package ownership

import "sort"

type nodeState struct {
	id       NodeID
	alive    bool
	capacity int64
	used     int64
	replicas map[ObjectID]struct{}
}

type replicaState struct {
	node    NodeID
	size    int64
	spilled bool
}

type objectState struct {
	id    ObjectID
	owner NodeID
	size  int64

	alive     bool
	collected bool
	lost      bool
	ownerDied bool
	spilled   bool
	pending   bool

	refs RefCounts

	pendingErr     error
	lineageTrimmed bool
	lineageErr     error

	locations map[NodeID]*replicaState
	local     map[uint64]*LocalRef
	borrows   map[uint64]*BorrowToken

	// nestedBy counts incoming nested refs from each carrier object.
	nestedBy map[ObjectID]int
	// nestedTargets counts outgoing nested refs held by this carrier.
	nestedTargets map[ObjectID]int

	entry *lineageEntry

	seq uint64
}

type taskState struct {
	id    TaskID
	owner NodeID
	spec  TaskSpec

	state          TaskState
	err            error
	submitted      []ObjectID
	retries        int
	attempts       int
	lineageTrimmed bool
	seq            uint64
}

type lineageEntry struct {
	active  bool
	task    *taskState
	spec    TaskSpec
	inputs  []ObjectID
	outputs []ObjectID
	bytes   int64
	seq     uint64
	holders int
	pinned  int
}

type nestedLink struct {
	id           uint64
	object       ObjectID
	carrier      ObjectID
	carrierOwner NodeID
	borrower     NodeID
}

type gcQueue struct {
	e         *Engine
	queue     []ObjectID
	collected []ObjectID
}

func (g *gcQueue) push(id ObjectID) {
	g.queue = append(g.queue, id)
}

func (g *gcQueue) run() {
	for len(g.queue) > 0 {
		id := g.queue[0]
		g.queue = g.queue[1:]
		ob := g.e.objects[id]
		if ob == nil || !ob.alive || ob.ownerDied || ob.pending || ob.refs.Total() != 0 {
			continue
		}
		g.e.collectObjectLocked(ob, g)
	}
}

func (e *Engine) collectObjectLocked(ob *objectState, g *gcQueue) {
	if ob == nil || !ob.alive {
		return
	}
	ob.alive = false
	ob.collected = true

	e.removeAllReplicasLocked(ob, false)
	e.releaseOutgoingNestedLocked(ob, g)
	ob.local = nil
	ob.borrows = nil
	ob.nestedTargets = nil
	ob.nestedBy = nil

	if ob.entry != nil {
		entry := ob.entry
		ob.entry = nil
		entry.holders--
		if entry.holders <= 0 {
			e.dropLineageLocked(entry, false, g)
		}
	}
	ob.refs = RefCounts{}
	g.collected = append(g.collected, ob.id)
}

func (e *Engine) incRefLocked(ob *objectState, kind RefKind) error {
	if ob == nil || !ob.alive {
		return ErrObjectCollected
	}
	if ob.ownerDied {
		return &OwnerDiedError{Object: ob.id, Owner: ob.owner, Detail: "object is no longer owned"}
	}
	ob.refs.add(kind, 1)
	return nil
}

func (e *Engine) decRefLocked(ob *objectState, kind RefKind, g *gcQueue) {
	if ob == nil || !ob.alive {
		return
	}
	if ob.refs.Get(kind) > 0 {
		ob.refs.add(kind, -1)
	}
	if ob.refs.Total() == 0 {
		g.push(ob.id)
	}
}

func (e *Engine) removeReplicaLocked(ob *objectState, n *nodeState, markLost bool) {
	if ob == nil || n == nil {
		return
	}
	rep, ok := ob.locations[n.id]
	if !ok {
		return
	}
	if !rep.spilled {
		n.used -= rep.size
		if n.used < 0 {
			n.used = 0
		}
	}
	delete(ob.locations, n.id)
	delete(n.replicas, ob.id)
	ob.spilled = anySpilledReplica(ob.locations)
	if markLost && ob.alive && !ob.ownerDied && len(ob.locations) == 0 {
		ob.lost = true
	}
}

func (e *Engine) removeAllReplicasLocked(ob *objectState, markLost bool) {
	if ob == nil {
		return
	}
	ids := make([]NodeID, 0, len(ob.locations))
	for id := range ob.locations {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	for _, id := range ids {
		e.removeReplicaLocked(ob, e.nodes[id], markLost)
	}
	if markLost && ob.alive && !ob.ownerDied && len(ob.locations) == 0 {
		ob.lost = true
	}
	ob.spilled = false
}

func anySpilledReplica(replicas map[NodeID]*replicaState) bool {
	for _, rep := range replicas {
		if rep.spilled {
			return true
		}
	}
	return false
}

func (e *Engine) hasLiveReplicaLocked(ob *objectState) bool {
	if ob == nil {
		return false
	}
	for id := range ob.locations {
		if n := e.nodes[id]; n != nil && n.alive {
			return true
		}
	}
	return false
}
