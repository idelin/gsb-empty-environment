package rediscluster

import "sync"

// SlotState is the routing state of a slot as seen by a single node.
type SlotState int

const (
	// Owned: the slot is fully owned by the node.
	Owned SlotState = iota
	// Migrating: the slot is being migrated from this node to a peer.
	Migrating
	// Importing: the slot is being imported from a peer into this node.
	Importing
	// Remote: the slot belongs to another node.
	Remote
)

// String returns the textual slot state.
func (s SlotState) String() string {
	switch s {
	case Owned:
		return "OWNED"
	case Migrating:
		return "MIGRATING"
	case Importing:
		return "IMPORTING"
	case Remote:
		return "REMOTE"
	default:
		return "UNKNOWN"
	}
}

// slotRoute is the node-local view of a slot.
type slotRoute struct {
	state SlotState
	// peer is the migration destination (Migrating), migration source
	// (Importing) or current owner (Remote).
	peer string
	// epoch is the configEpoch of the last SETSLOT NODE assignment for the
	// slot.
	epoch uint64
}

// Node is a single Redis Cluster node: it owns an in-memory key store and the
// routing state of every hash slot.
type Node struct {
	addr string
	id   string

	mu     sync.RWMutex
	keys   map[string]string
	routes [HashSlots]slotRoute
}

// NewNode creates a node identified by addr. Every slot starts in the REMOTE
// state with no owner.
func NewNode(addr string) *Node {
	return &Node{
		addr: addr,
		id:   addr,
		keys: make(map[string]string),
	}
}

// NewNodeWithID creates a node with an explicit cluster node id, which is
// used as the deterministic tie-breaker in configEpoch arbitration.
func NewNodeWithID(addr, id string) *Node {
	n := NewNode(addr)
	n.id = id
	return n
}

// Addr returns the node address.
func (n *Node) Addr() string { return n.addr }

// ID returns the cluster node id.
func (n *Node) ID() string { return n.id }

// Session is a client connection to a node. The ASKING flag is connection
// scoped and strictly one shot.
type Session struct {
	node   *Node
	mu     sync.Mutex
	asking bool
	closed bool
}

// Session returns a new client session on this node.
func (n *Node) Session() *Session {
	return &Session{node: n}
}

// Close releases the session.
func (s *Session) Close() {
	s.mu.Lock()
	s.closed = true
	s.asking = false
	s.mu.Unlock()
}

// Asking sets the one-shot ASKING flag. The next command targeting an
// IMPORTING slot is allowed to execute; the flag is then cleared regardless
// of the command outcome.
func (s *Session) Asking() error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return ErrInvalidSession
	}
	s.asking = true
	return nil
}

// consumeAsking reads and atomically clears the one-shot ASKING flag.
func (s *Session) consumeAsking() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	asking := s.asking
	s.asking = false
	return asking
}

// begin validates the session and consumes the ASKING flag at command read
// time, matching the Redis behaviour where ASKING is cleared as soon as the
// following command is processed.
func (s *Session) begin() (*Node, bool, error) {
	if s == nil || s.node == nil {
		return nil, false, ErrInvalidSession
	}
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return nil, false, ErrInvalidSession
	}
	asking := s.asking
	s.asking = false
	s.mu.Unlock()
	return s.node, asking, nil
}

// route returns the local route of slot.
func (n *Node) route(slot int) slotRoute {
	n.mu.RLock()
	defer n.mu.RUnlock()
	return n.routes[slot]
}

// Get serves a single-key GET.
func (s *Session) Get(key string) (string, error) {
	node, asking, err := s.begin()
	if err != nil {
		return "", err
	}
	slot := Slot(key)

	node.mu.RLock()
	defer node.mu.RUnlock()

	r := node.routes[slot]
	switch r.state {
	case Owned:
	case Migrating:
		if _, ok := node.keys[key]; ok {
			return node.keys[key], nil
		}
		return "", &AskError{TargetSlot: slot, TargetNode: r.peer}
	case Importing:
		if !asking {
			return "", &MovedError{TargetSlot: slot, TargetNode: r.peer}
		}
	case Remote:
		return "", &MovedError{TargetSlot: slot, TargetNode: r.peer}
	default:
		return "", &ClusterDownError{TargetSlot: slot}
	}

	value, ok := node.keys[key]
	if !ok {
		return "", ErrNil
	}
	return value, nil
}

// Set serves a single-key SET.
func (s *Session) Set(key, value string) error {
	node, asking, err := s.begin()
	if err != nil {
		return err
	}
	slot := Slot(key)

	node.mu.Lock()
	defer node.mu.Unlock()

	r := node.routes[slot]
	switch r.state {
	case Owned:
	case Migrating:
		if _, ok := node.keys[key]; ok {
			node.keys[key] = value
			return nil
		}
		return &AskError{TargetSlot: slot, TargetNode: r.peer}
	case Importing:
		if !asking {
			return &MovedError{TargetSlot: slot, TargetNode: r.peer}
		}
	case Remote:
		return &MovedError{TargetSlot: slot, TargetNode: r.peer}
	default:
		return &ClusterDownError{TargetSlot: slot}
	}

	node.keys[key] = value
	return nil
}

// MGet serves a multi-key GET. All keys must hash to the same slot.
// Missing keys are returned as nil values, mirroring Redis MGET.
func (s *Session) MGet(keys ...string) ([]*string, error) {
	if len(keys) == 0 {
		return nil, ErrWrongArguments
	}
	node, asking, err := s.begin()
	if err != nil {
		return nil, err
	}
	slot := Slot(keys[0])
	for _, key := range keys[1:] {
		if Slot(key) != slot {
			return nil, ErrCrossSlot
		}
	}

	node.mu.RLock()
	defer node.mu.RUnlock()

	r := node.routes[slot]
	switch r.state {
	case Owned:
	case Importing:
		if !asking {
			return nil, &MovedError{TargetSlot: slot, TargetNode: r.peer}
		}
	case Remote:
		return nil, &MovedError{TargetSlot: slot, TargetNode: r.peer}
	case Migrating:
		present, missing := node.classifyKeys(keys)
		if missing == len(keys) {
			return nil, &AskError{TargetSlot: slot, TargetNode: r.peer}
		}
		if present > 0 && missing > 0 {
			return nil, ErrTryAgain
		}
	}

	values := make([]*string, len(keys))
	for i, key := range keys {
		if value, ok := node.keys[key]; ok {
			v := value
			values[i] = &v
		}
	}
	return values, nil
}

// MSet serves a multi-key SET atomically. All keys must hash to the same
// slot.
func (s *Session) MSet(pairs map[string]string) error {
	if len(pairs) == 0 {
		return ErrWrongArguments
	}
	keys := make([]string, 0, len(pairs))
	for key := range pairs {
		keys = append(keys, key)
	}
	node, asking, err := s.begin()
	if err != nil {
		return err
	}
	slot := Slot(keys[0])
	for _, key := range keys[1:] {
		if Slot(key) != slot {
			return ErrCrossSlot
		}
	}

	node.mu.Lock()
	defer node.mu.Unlock()

	r := node.routes[slot]
	switch r.state {
	case Owned:
	case Importing:
		if !asking {
			return &MovedError{TargetSlot: slot, TargetNode: r.peer}
		}
	case Remote:
		return &MovedError{TargetSlot: slot, TargetNode: r.peer}
	case Migrating:
		present, missing := node.classifyKeys(keys)
		if missing == len(keys) {
			return &AskError{TargetSlot: slot, TargetNode: r.peer}
		}
		if present > 0 && missing > 0 {
			return ErrTryAgain
		}
	}

	for key, value := range pairs {
		node.keys[key] = value
	}
	return nil
}

// classifyKeys reports how many of keys are present locally and how many are
// missing. Callers must hold node.mu.
func (n *Node) classifyKeys(keys []string) (present, missing int) {
	for _, key := range keys {
		if _, ok := n.keys[key]; ok {
			present++
		} else {
			missing++
		}
	}
	return present, missing
}

// localGet is the local-store read used by migration tooling.
func (n *Node) localGet(key string) (string, bool) {
	n.mu.RLock()
	defer n.mu.RUnlock()
	value, ok := n.keys[key]
	return value, ok
}

// localDelete removes a key from the local store and returns whether it
// existed. Used by atomic MIGRATE.
func (n *Node) localDelete(key string) bool {
	n.mu.Lock()
	defer n.mu.Unlock()
	if _, ok := n.keys[key]; !ok {
		return false
	}
	delete(n.keys, key)
	return true
}

// localPut writes a key into the local store. Used by atomic MIGRATE.
func (n *Node) localPut(key, value string) {
	n.mu.Lock()
	defer n.mu.Unlock()
	n.keys[key] = value
}

// KeyCount returns the number of keys currently stored on the node.
func (n *Node) KeyCount() int {
	n.mu.RLock()
	defer n.mu.RUnlock()
	return len(n.keys)
}

// SlotState returns the current state of slot on the node.
func (n *Node) SlotState(slot int) SlotState {
	n.mu.RLock()
	defer n.mu.RUnlock()
	return n.routes[slot].state
}

// SlotEpoch returns the configEpoch recorded for slot on the node.
func (n *Node) SlotEpoch(slot int) uint64 {
	n.mu.RLock()
	defer n.mu.RUnlock()
	return n.routes[slot].epoch
}

// SlotPeer returns the peer address associated with the slot route, or an
// empty string when none is set.
func (n *Node) SlotPeer(slot int) string {
	n.mu.RLock()
	defer n.mu.RUnlock()
	return n.routes[slot].peer
}

// --- SETSLOT state machine primitives -------------------------------------

// SetSlotMigrating marks slot as MIGRATING towards dst (CLUSTER SETSLOT
// MIGRATING).
func (n *Node) SetSlotMigrating(slot int, dst string) error {
	n.mu.Lock()
	defer n.mu.Unlock()
	switch n.routes[slot].state {
	case Owned, Migrating:
	default:
		return ErrSlotBusy
	}
	n.routes[slot] = slotRoute{state: Migrating, peer: dst, epoch: n.routes[slot].epoch}
	return nil
}

// SetSlotImporting marks slot as IMPORTING from src (CLUSTER SETSLOT
// IMPORTING).
func (n *Node) SetSlotImporting(slot int, src string) error {
	n.mu.Lock()
	defer n.mu.Unlock()
	switch n.routes[slot].state {
	case Remote, Importing:
	default:
		return ErrSlotBusy
	}
	n.routes[slot] = slotRoute{state: Importing, peer: src, epoch: n.routes[slot].epoch}
	return nil
}

// SetSlotNode assigns ownership of slot to the node under configEpoch
// (CLUSTER SETSLOT NODE). Any transient MIGRATING/IMPORTING state is cleared.
func (n *Node) SetSlotNode(slot int, epoch uint64) {
	n.mu.Lock()
	defer n.mu.Unlock()
	n.routes[slot] = slotRoute{state: Owned, peer: "", epoch: epoch}
}

// SetSlotRemote records that slot is owned by owner at configEpoch.
func (n *Node) SetSlotRemote(slot int, owner string, epoch uint64) {
	n.mu.Lock()
	defer n.mu.Unlock()
	n.routes[slot] = slotRoute{state: Remote, peer: owner, epoch: epoch}
}

// SetSlotStable restores slot to the OWNED state without an epoch change,
// clearing any MIGRATING marker (CLUSTER SETSLOT STABLE).
func (n *Node) SetSlotStable(slot int) {
	n.mu.Lock()
	defer n.mu.Unlock()
	n.routes[slot] = slotRoute{state: Owned, peer: "", epoch: n.routes[slot].epoch}
}

// resetImporting clears an IMPORTING marker back to REMOTE during rollback.
func (n *Node) resetImporting(slot int) {
	n.mu.Lock()
	defer n.mu.Unlock()
	if n.routes[slot].state == Importing {
		n.routes[slot] = slotRoute{state: Remote, peer: n.routes[slot].peer, epoch: n.routes[slot].epoch}
	}
}
