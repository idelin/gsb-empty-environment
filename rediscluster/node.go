package rediscluster

import "sync"

// OpType enumerates the data-plane commands modelled by the package.
type OpType int

const (
	OpGet OpType = iota
	OpSet
	OpDel
	OpMGet
	OpMSet
)

// Item is one key/value element inside a multi-key operation or result.
type Item struct {
	Key   string
	Value string
	// Found reports key presence. MGET results carry Found=false for missing
	// keys while Value stays empty; MSET/DEL elements are always Found=true.
	Found bool
}

// Op is a routed command. Single-key commands use Key/Value; MGET/MSET carry
// Items. Construct it with NewGet, NewSet, NewDel, NewMGet or NewMSet.
type Op struct {
	Type  OpType
	Key   string
	Value string
	Items []Item
}

func NewGet(key string) Op { return Op{Type: OpGet, Key: key} }

func NewSet(key, value string) Op { return Op{Type: OpSet, Key: key, Value: value} }

func NewDel(key string) Op { return Op{Type: OpDel, Key: key} }

func NewMGet(keys ...string) Op {
	items := make([]Item, len(keys))
	for i, key := range keys {
		items[i] = Item{Key: key}
	}
	return Op{Type: OpMGet, Items: items}
}

func NewMSet(items ...Item) Op { return Op{Type: OpMSet, Items: items} }

// OpResult is the outcome of executing an Op against a node.
type OpResult struct {
	Type  OpType
	Key   string
	Value string
	Found bool
	Items []Item
}

// Node is a single cluster master: it owns a key space, a local view of the
// cluster slot table, and optional MIGRATING/IMPORTING migration state.
type Node struct {
	mu sync.Mutex

	id   string
	addr string

	// data is the local key/value store.
	data map[string]string

	// slots maps every slot to the node that this node currently believes
	// owns it together with the claiming node's configEpoch.
	slots map[int]slotClaim

	// migrating[slot] is the destination address while this node is the
	// migration source of slot; importing[slot] is the source address while
	// this node is the import target. The two maps are mutually exclusive for
	// a given slot and never propagated through gossip.
	migrating map[int]string
	importing map[int]string

	// epoch is this node's current configEpoch (the epoch of its newest slot
	// assignment), per the Redis Cluster configEpoch model.
	epoch uint64
}

// slotClaim is one entry in a node's local slot-to-owner view.
type slotClaim struct {
	ownerAddr string
	epoch     uint64
}

// NodeView is an immutable snapshot of one node's slot-table view, exchanged
// through the gossip/configuration-merge process.
type NodeView struct {
	NodeID   string
	Addr     string
	Epoch    uint64
	SlotView map[int]OwnerEpoch
}

// OwnerEpoch pairs a slot owner address with the claiming epoch.
type OwnerEpoch struct {
	OwnerAddr string
	Epoch     uint64
}

// Session represents one client connection. The ASKING flag is strictly
// one-shot: the node consumes it while admitting the next command, exactly
// like Redis's per-connection ASKING state.
type Session struct {
	node   *Node
	asking bool
}

// NewSession opens a client session against node.
func (n *Node) NewSession() *Session {
	return &Session{node: n}
}

// Asking marks the session so that its next command is admitted against an
// IMPORTING slot. The flag is consumed by the first following Execute call.
func (s *Session) Asking() {
	s.asking = true
}

// ID returns the cluster-unique node identifier.
func (n *Node) ID() string { return n.id }

// Addr returns the address embedded in MOVED/ASK redirections.
func (n *Node) Addr() string { return n.addr }

// ConfigEpoch returns the node's current configEpoch.
func (n *Node) ConfigEpoch() uint64 {
	n.mu.Lock()
	defer n.mu.Unlock()
	return n.epoch
}

// keys returns the operation's keys in command order and validates shapes.
func (o Op) keys() ([]string, error) {
	switch o.Type {
	case OpGet, OpSet, OpDel:
		if o.Key == "" {
			return nil, ErrEmptyKey
		}
		return []string{o.Key}, nil
	case OpMGet, OpMSet:
		if len(o.Items) == 0 {
			return nil, ErrEmptyKey
		}
		keys := make([]string, len(o.Items))
		for i, item := range o.Items {
			if item.Key == "" {
				return nil, ErrEmptyKey
			}
			keys[i] = item.Key
		}
		return keys, nil
	default:
		return nil, ErrUnknownOp
	}
}

// Execute runs op on the node, applying the full Redis Cluster admission
// rules for owned, MIGRATING and IMPORTING slots. The session's ASKING flag,
// when set, is consumed by this call regardless of its outcome.
func (n *Node) Execute(session *Session, op Op) (*OpResult, error) {
	if session == nil {
		session = &Session{node: n}
	} else if session.node != n {
		return nil, ErrSessionMismatch
	}

	keys, err := op.keys()
	if err != nil {
		return nil, err
	}

	n.mu.Lock()
	defer n.mu.Unlock()

	// ASKING is strictly one-shot: consume it before admission, mirroring the
	// server-side behavior of Redis Cluster.
	asking := session.asking
	session.asking = false

	if err := n.admitLocked(keys, asking); err != nil {
		return nil, err
	}
	return n.applyLocked(op), nil
}

// admitLocked enforces CROSSSLOT and the MIGRATING/IMPORTING routing rules.
func (n *Node) admitLocked(keys []string, asking bool) error {
	slot, err := checkSameSlot(keys)
	if err != nil {
		return err
	}

	if dst, migrating := n.migrating[slot]; migrating {
		if len(keys) > 1 {
			// Multi-key commands against a MIGRATING slot may see a split
			// key set; Redis always answers TRYAGAIN until cut-over.
			return ErrTryAgain
		}
		if _, ok := n.data[keys[0]]; !ok {
			// The single key already left (or never arrived): redirect the
			// client temporarily to the import target.
			return askError(slot, dst)
		}
		return nil
	}

	if src, importing := n.importing[slot]; importing {
		if !asking {
			// This node is not yet the slot owner, so without the one-shot
			// ASKING marker the client is told to go back to the owner.
			return movedError(slot, src)
		}
		return nil
	}

	claim, known := n.slots[slot]
	if !known {
		return ErrClusterDown
	}
	if claim.ownerAddr != n.addr {
		// Steady-state wrong-node request: permanent redirection to owner.
		return movedError(slot, claim.ownerAddr)
	}
	return nil
}

// applyLocked mutates or reads the local key store. Caller holds n.mu and the
// command has already passed admission.
func (n *Node) applyLocked(op Op) *OpResult {
	switch op.Type {
	case OpGet:
		value, found := n.data[op.Key]
		return &OpResult{Type: OpGet, Key: op.Key, Value: value, Found: found}
	case OpSet:
		n.data[op.Key] = op.Value
		return &OpResult{Type: OpSet, Key: op.Key, Value: op.Value, Found: true}
	case OpDel:
		_, found := n.data[op.Key]
		delete(n.data, op.Key)
		return &OpResult{Type: OpDel, Key: op.Key, Found: found}
	case OpMGet:
		items := make([]Item, len(op.Items))
		for i, item := range op.Items {
			value, found := n.data[item.Key]
			items[i] = Item{Key: item.Key, Value: value, Found: found}
		}
		return &OpResult{Type: OpMGet, Items: items}
	default: // OpMSet
		items := make([]Item, len(op.Items))
		for i, item := range op.Items {
			n.data[item.Key] = item.Value
			items[i] = Item{Key: item.Key, Value: item.Value, Found: true}
		}
		return &OpResult{Type: OpMSet, Items: items}
	}
}

// DataSize reports the number of locally stored keys.
func (n *Node) DataSize() int {
	n.mu.Lock()
	defer n.mu.Unlock()
	return len(n.data)
}

// LocalGet exposes a key for tests/control-plane inspection.
func (n *Node) LocalGet(key string) (string, bool) {
	n.mu.Lock()
	defer n.mu.Unlock()
	value, ok := n.data[key]
	return value, ok
}

// SnapshotView returns this node's immutable slot table for gossip exchange.
func (n *Node) SnapshotView() NodeView {
	n.mu.Lock()
	defer n.mu.Unlock()
	view := make(map[int]OwnerEpoch, len(n.slots))
	for slot, claim := range n.slots {
		view[slot] = OwnerEpoch{OwnerAddr: claim.ownerAddr, Epoch: claim.epoch}
	}
	return NodeView{NodeID: n.id, Addr: n.addr, Epoch: n.epoch, SlotView: view}
}

// SlotView returns the owner and epoch this node records for slot.
func (n *Node) SlotView(slot int) (OwnerEpoch, bool) {
	n.mu.Lock()
	defer n.mu.Unlock()
	claim, ok := n.slots[slot]
	if !ok {
		return OwnerEpoch{}, false
	}
	return OwnerEpoch{OwnerAddr: claim.ownerAddr, Epoch: claim.epoch}, true
}

// MigrationState reports the node's transient state for slot. Exactly one of
// migratingAddr/importingAddr is non-empty while migration is active.
func (n *Node) MigrationState(slot int) (migratingAddr string, importingAddr string) {
	n.mu.Lock()
	defer n.mu.Unlock()
	return n.migrating[slot], n.importing[slot]
}

// localKeysLocked returns up to limit keys hashing to slot (0 means all).
func (n *Node) localKeysLocked(slot, limit int) []string {
	var keys []string
	for key := range n.data {
		if HashSlot(key) != slot {
			continue
		}
		keys = append(keys, key)
		if limit > 0 && len(keys) >= limit {
			break
		}
	}
	return keys
}

// lessNodeID provides a global deadlock-avoiding lock order for node mutexes.
func lessNodeID(a, b *Node) bool { return a.id < b.id }
