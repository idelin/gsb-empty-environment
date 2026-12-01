package mvkv

import "bytes"

// CmpTarget identifies the field of a key that a Cmp inspects.
type CmpTarget int

const (
	// CmpVersion compares the key's version (0 for a missing key).
	CmpVersion CmpTarget = iota
	// CmpCreateRevision compares the key's create revision.
	CmpCreateRevision
	// CmpModRevision compares the key's mod revision.
	CmpModRevision
	// CmpValue compares the key's value (empty bytes for a missing key).
	CmpValue
	// CmpLease compares the key's bound lease ID (0 when unbound/missing).
	CmpLease
)

// CmpOp is the comparison operator.
type CmpOp int

const (
	// CmpEqual means target == value.
	CmpEqual CmpOp = iota
	// CmpNotEqual means target != value.
	CmpNotEqual
	// CmpGreater means target > value (lexicographic for CmpValue).
	CmpGreater
	// CmpLess means target < value (lexicographic for CmpValue).
	CmpLess
)

// Cmp is one compare-and-swap predicate.
type Cmp struct {
	Key    []byte
	Target CmpTarget
	Op     CmpOp
	// IntValue is used for the revision/version/lease targets.
	IntValue int64
	// BytesValue is used for CmpValue.
	BytesValue []byte
}

// OpType selects what an Op does.
type OpType int

const (
	// OpRange reads a single key.
	OpRange OpType = iota
	// OpRangePrefix reads every key with a prefix.
	OpRangePrefix
	// OpPut writes a key.
	OpPut
	// OpDelete removes a single key.
	OpDelete
	// OpDeletePrefix removes every key with a prefix.
	OpDeletePrefix
)

// Op is one transaction operation.
type Op struct {
	Type    OpType
	Key     []byte
	Value   []byte
	LeaseID int64
}

// OpResponse captures the outcome of one Op inside a Txn.
type OpResponse struct {
	Type OpType
	// Range is populated for OpRange / OpRangePrefix.
	Range *RangeResponse
	// Put is populated for OpPut.
	Put *PutResponse
	// Delete is populated for OpDelete / OpDeletePrefix.
	Delete *DeleteResponse
	// Err carries an operation level failure (e.g. unknown lease); when set,
	// the whole transaction aborts without applying any mutation.
	Err error
}

// TxnResponse is the result of committing a transaction.
type TxnResponse struct {
	// Succeeded reports whether the If predicates all held and Then ran.
	Succeeded bool
	// Revision is the revision under which the chosen branch was applied. A
	// read-only or empty branch leaves the revision unchanged and this holds
	// the current revision.
	Revision int64
	// Responses are the per-op results in the same order as the branch.
	Responses []*OpResponse
}

// Txn is a compare-and-swap transaction. Exactly one of Then or Else executes,
// atomically, under the engine write lock. All mutations inside the chosen
// branch commit under a single shared revision.
type Txn struct {
	e    *Engine
	ifs  []Cmp
	then []Op
	els  []Op
}

// Txn starts building a new transaction on the engine.
func (e *Engine) Txn() *Txn {
	return &Txn{e: e}
}

// If adds predicates. All must hold for Then to execute.
func (t *Txn) If(cmps ...Cmp) *Txn {
	t.ifs = append(t.ifs, cmps...)
	return t
}

// Then sets the operations run when every predicate holds.
func (t *Txn) Then(ops ...Op) *Txn {
	t.then = append(t.then, ops...)
	return t
}

// Else sets the operations run when any predicate fails.
func (t *Txn) Else(ops ...Op) *Txn {
	t.els = append(t.els, ops...)
	return t
}

// Commit evaluates the predicates and atomically applies exactly one branch.
func (t *Txn) Commit() (*TxnResponse, error) {
	t.e.mu.Lock()
	defer t.e.mu.Unlock()

	ok := true
	for _, c := range t.ifs {
		if !evalCmp(t.e, c) {
			ok = false
			break
		}
	}
	branch := t.els
	if ok {
		branch = t.then
	}

	// Validate the whole branch before touching any state so an error aborts
	// the transaction cleanly.
	for _, op := range branch {
		if op.Type == OpPut && op.LeaseID != 0 {
			if _, exists := t.e.leases[op.LeaseID]; !exists {
				return nil, ErrLeaseNotFound
			}
		}
	}

	resp := &TxnResponse{Succeeded: ok, Revision: t.e.rev}
	branchRev := int64(0)
	ensureRev := func() int64 {
		if branchRev == 0 {
			branchRev = t.e.advance()
		}
		return branchRev
	}

	for _, op := range branch {
		or := &OpResponse{Type: op.Type}
		switch op.Type {
		case OpRange:
			rr := &RangeResponse{Revision: t.e.rev}
			if kv, found := t.e.kv[string(op.Key)]; found {
				rr.Kvs = []*KeyValue{kv.clone()}
				rr.Count = 1
			}
			or.Range = rr
		case OpRangePrefix:
			or.Range = &RangeResponse{
				Revision: t.e.rev,
				Kvs:      rangePrefixLocked(t.e, op.Key),
			}
			or.Range.Count = int64(len(or.Range.Kvs))
		case OpPut:
			rev := ensureRev()
			pr, err := t.e.putAtRevision(rev, op.Key, op.Value, op.LeaseID)
			if err != nil {
				return nil, err
			}
			or.Put = pr
		case OpDelete, OpDeletePrefix:
			or.Delete = t.e.deleteAtRevisionLazy(&branchRev, op.Key, op.Type == OpDeletePrefix)
		}
		resp.Responses = append(resp.Responses, or)
	}

	if branchRev != 0 {
		resp.Revision = branchRev
		// All ops of the branch share one revision; dispatch the accumulated
		// events exactly once, preserving user operation order.
		t.e.dispatch(branchRev, t.e.history[branchRev])
	}
	return resp, nil
}

// putAtRevision applies a put under an already allocated revision. Caller must
// hold e.mu in write mode and must have validated the lease.
func (e *Engine) putAtRevision(rev int64, key, value []byte, leaseID int64) (*PutResponse, error) {
	if leaseID != 0 {
		if _, ok := e.leases[leaseID]; !ok {
			return nil, ErrLeaseNotFound
		}
	}
	ks := string(key)
	var prev *KeyValue
	if old, ok := e.kv[ks]; ok {
		prev = old.clone()
		if old.Lease != 0 && old.Lease != leaseID {
			e.detachLocked(old.Lease, ks)
		}
	}

	kv := &KeyValue{
		Key:            append([]byte(nil), key...),
		Value:          append([]byte(nil), value...),
		CreateRevision: rev,
		ModRevision:    rev,
		Version:        1,
		Lease:          leaseID,
	}
	if prev != nil {
		kv.CreateRevision = prev.CreateRevision
		kv.Version = prev.Version + 1
	}
	e.kv[ks] = kv

	if leaseID != 0 {
		set := e.leaseKeys[leaseID]
		if set == nil {
			set = make(map[string]struct{})
			e.leaseKeys[leaseID] = set
		}
		set[ks] = struct{}{}
	}

	ev := &Event{Type: EventPut, Kv: kv.clone(), PrevKv: prev}
	e.history[rev] = append(e.history[rev], ev)
	return &PutResponse{Revision: rev, PrevKv: prev}, nil
}

// deleteAtRevisionLazy applies a delete, allocating the branch revision only
// when at least one key is actually removed. Caller must hold e.mu in write
// mode.
func (e *Engine) deleteAtRevisionLazy(branchRev *int64, target []byte, isPrefix bool) *DeleteResponse {
	resp := &DeleteResponse{Revision: e.rev}

	var victims []string
	if isPrefix {
		p := string(target)
		for k := range e.kv {
			if hasPrefix(k, p) {
				victims = append(victims, k)
			}
		}
	} else if _, ok := e.kv[string(target)]; ok {
		victims = append(victims, string(target))
	}
	if len(victims) == 0 {
		return resp
	}

	if *branchRev == 0 {
		*branchRev = e.advance()
	}
	rev := *branchRev
	resp.Revision = rev

	for _, ks := range victims {
		old := e.kv[ks]
		prev := old.clone()
		if old.Lease != 0 {
			e.detachLocked(old.Lease, ks)
		}
		delete(e.kv, ks)

		dead := old.clone()
		dead.ModRevision = rev
		ev := &Event{Type: EventDelete, Kv: dead, PrevKv: prev}
		e.history[rev] = append(e.history[rev], ev)
		resp.Deleted++
		resp.PrevKvs = append(resp.PrevKvs, prev)
	}
	return resp
}

// evalCmp evaluates one predicate against current live state. Caller must hold
// e.mu (the commit path holds the write lock).
func evalCmp(e *Engine, c Cmp) bool {
	kv, exists := e.kv[string(c.Key)]
	var intVal int64
	var bytesVal []byte

	switch c.Target {
	case CmpVersion:
		if exists {
			intVal = kv.Version
		}
	case CmpCreateRevision:
		if exists {
			intVal = kv.CreateRevision
		}
	case CmpModRevision:
		if exists {
			intVal = kv.ModRevision
		}
	case CmpLease:
		if exists {
			intVal = kv.Lease
		}
	case CmpValue:
		if exists {
			bytesVal = kv.Value
		}
	}

	switch c.Op {
	case CmpEqual, CmpNotEqual:
		var eq bool
		if c.Target == CmpValue {
			eq = bytes.Equal(bytesVal, c.BytesValue)
		} else {
			eq = intVal == c.IntValue
		}
		if c.Op == CmpEqual {
			return eq
		}
		return !eq
	case CmpGreater, CmpLess:
		var less, greater bool
		if c.Target == CmpValue {
			cmp := bytes.Compare(bytesVal, c.BytesValue)
			less = cmp < 0
			greater = cmp > 0
		} else {
			less = intVal < c.IntValue
			greater = intVal > c.IntValue
		}
		if c.Op == CmpLess {
			return less
		}
		return greater
	}
	return false
}
