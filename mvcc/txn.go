package mvcc

import "bytes"

// CompareResult is the comparison operator of a Cmp.
type CompareResult int

const (
	CmpEqual CompareResult = iota
	CmpNotEqual
	CmpGreater
	CmpLess
)

// CompareTarget selects which key attribute a Cmp inspects.
type CompareTarget int

const (
	TargetVersion CompareTarget = iota
	TargetCreate
	TargetMod
	TargetValue
)

// Cmp is a single transactional comparison evaluated against the snapshot
// at the transaction's begin revision.
type Cmp struct {
	Key    []byte
	Target CompareTarget
	Result CompareResult
	IntVal int64
	Val    []byte
}

// CompareVersion compares the key's Version (0 if the key does not exist).
func CompareVersion(key []byte, result CompareResult, v int64) Cmp {
	return Cmp{Key: key, Target: TargetVersion, Result: result, IntVal: v}
}

// CompareCreateRevision compares the key's CreateRevision.
func CompareCreateRevision(key []byte, result CompareResult, rev int64) Cmp {
	return Cmp{Key: key, Target: TargetCreate, Result: result, IntVal: rev}
}

// CompareModRevision compares the key's ModRevision.
func CompareModRevision(key []byte, result CompareResult, rev int64) Cmp {
	return Cmp{Key: key, Target: TargetMod, Result: result, IntVal: rev}
}

// CompareValue compares the key's value.
func CompareValue(key []byte, result CompareResult, value []byte) Cmp {
	return Cmp{Key: key, Target: TargetValue, Result: result, Val: value}
}

type opType int

const (
	opRange opType = iota
	opPut
	opDelete
)

// Op is a single transactional operation.
type Op struct {
	typ    opType
	key    []byte
	end    []byte
	value  []byte
	lease  LeaseID
	limit  int64
	prevKV bool
}

// OpOption customizes an Op.
type OpOption func(*Op)

// OpWithRangeEnd makes the operation span [key, end).
func OpWithRangeEnd(end []byte) OpOption { return func(o *Op) { o.end = end } }

// OpWithPrefix makes the operation span every key sharing key as prefix.
func OpWithPrefix() OpOption {
	return func(o *Op) { o.end = GetPrefixRangeEnd(o.key) }
}

// OpWithLimit caps the number of pairs returned by a get operation.
func OpWithLimit(limit int64) OpOption { return func(o *Op) { o.limit = limit } }

// OpWithLease attaches a put to a lease.
func OpWithLease(id LeaseID) OpOption { return func(o *Op) { o.lease = id } }

// OpWithPrevKV makes put/delete responses carry the overwritten pairs.
func OpWithPrevKV() OpOption { return func(o *Op) { o.prevKV = true } }

// OpPut builds a put operation.
func OpPut(key, value []byte, opts ...OpOption) Op {
	o := Op{typ: opPut, key: key, value: value}
	for _, opt := range opts {
		opt(&o)
	}
	return o
}

// OpGet builds a get operation.
func OpGet(key []byte, opts ...OpOption) Op {
	o := Op{typ: opRange, key: key}
	for _, opt := range opts {
		opt(&o)
	}
	return o
}

// OpDelete builds a delete operation.
func OpDelete(key []byte, opts ...OpOption) Op {
	o := Op{typ: opDelete, key: key}
	for _, opt := range opts {
		opt(&o)
	}
	return o
}

// PutResponse is the result of a transactional put.
type PutResponse struct {
	PrevKv *KeyValue
}

// DeleteRangeResponse is the result of a transactional delete.
type DeleteRangeResponse struct {
	Deleted int64
	PrevKvs []KeyValue
}

// ResponseOp wraps the result of one transactional operation.
type ResponseOp struct {
	Range  *RangeResponse
	Put    *PutResponse
	Delete *DeleteRangeResponse
}

// TxnResponse is the outcome of a committed transaction.
type TxnResponse struct {
	Succeeded bool
	Rev       int64
	Responses []ResponseOp
}

// Txn is a fluent transactional builder. Comparisons and reads are
// evaluated against the snapshot at the transaction's begin revision; all
// writes of a committed transaction share one main revision with
// increasing sub revisions in statement order.
type Txn interface {
	If(...Cmp) Txn
	Then(...Op) Txn
	Else(...Op) Txn
	Commit() (*TxnResponse, error)
}

type txn struct {
	s       *Store
	ws      *WatchableStore
	ifs     []Cmp
	thenOps []Op
	elseOps []Op
}

// Txn starts a transaction on the store.
func (s *Store) Txn() Txn { return &txn{s: s} }

func (t *txn) If(cs ...Cmp) Txn   { t.ifs = append(t.ifs, cs...); return t }
func (t *txn) Then(ops ...Op) Txn { t.thenOps = append(t.thenOps, ops...); return t }
func (t *txn) Else(ops ...Op) Txn { t.elseOps = append(t.elseOps, ops...); return t }

func (t *txn) Commit() (*TxnResponse, error) {
	if t.ws == nil {
		return t.s.doTxn(t.ifs, t.thenOps, t.elseOps)
	}
	t.ws.mu.Lock()
	defer t.ws.mu.Unlock()
	resp, err := t.s.doTxn(t.ifs, t.thenOps, t.elseOps)
	if err != nil {
		return nil, err
	}
	t.ws.notify(t.s.Rev(), t.s.Changes())
	t.ws.syncWatchers()
	return resp, nil
}

func (s *Store) doTxn(ifs []Cmp, thenOps, elseOps []Op) (*TxnResponse, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	beginRev := s.currentRev.Main
	if beginRev < s.compactMainRev {
		return nil, ErrCompacted
	}
	succeeded := true
	for _, c := range ifs {
		if !s.evalCmp(c, beginRev) {
			succeeded = false
			break
		}
	}
	ops := thenOps
	if !succeeded {
		ops = elseOps
	}
	resp := &TxnResponse{Succeeded: succeeded}
	s.batch = s.batch[:0]
	for _, op := range ops {
		ro, err := s.applyOp(op, beginRev)
		if err != nil {
			return nil, err
		}
		resp.Responses = append(resp.Responses, ro)
	}
	s.endBatch()
	resp.Rev = s.currentRev.Main
	return resp, nil
}

func (s *Store) applyOp(op Op, beginRev int64) (ResponseOp, error) {
	// Once the transaction has produced writes, subsequent operations see
	// the transaction's own writes at the write revision (beginRev+1),
	// mirroring etcd's storeTxnWrite. Compares always use beginRev.
	rrev := beginRev
	if len(s.batch) > 0 {
		rrev = beginRev + 1
	}
	switch op.typ {
	case opRange:
		r := s.rangeKeysLocked(op.key, op.end, op.limit, rrev)
		return ResponseOp{Range: r}, nil
	case opPut:
		if err := s.checkLeaseLocked(op.lease); err != nil {
			return ResponseOp{}, err
		}
		var prev *KeyValue
		if p, ok := s.getLocked(op.key, rrev); ok {
			prev = &p
		}
		s.putLocked(op.key, op.value, op.lease, rrev)
		pr := &PutResponse{}
		if op.prevKV {
			pr.PrevKv = prev
		}
		return ResponseOp{Put: pr}, nil
	case opDelete:
		n, prevs := s.deleteRangeLocked(op.key, op.end, rrev)
		dr := &DeleteRangeResponse{Deleted: n}
		if op.prevKV {
			dr.PrevKvs = prevs
		}
		return ResponseOp{Delete: dr}, nil
	}
	return ResponseOp{}, nil
}

func (s *Store) evalCmp(c Cmp, rev int64) bool {
	kv, ok := s.getLocked(c.Key, rev)
	var ver, create, mod int64
	var val []byte
	if ok {
		ver, create, mod, val = kv.Version, kv.CreateRevision, kv.ModRevision, kv.Value
	}
	switch c.Target {
	case TargetVersion:
		return compareInt(ver, c.Result, c.IntVal)
	case TargetCreate:
		return compareInt(create, c.Result, c.IntVal)
	case TargetMod:
		return compareInt(mod, c.Result, c.IntVal)
	case TargetValue:
		return compareBytes(val, c.Result, c.Val)
	}
	return false
}

func compareInt(a int64, r CompareResult, b int64) bool {
	switch r {
	case CmpEqual:
		return a == b
	case CmpNotEqual:
		return a != b
	case CmpGreater:
		return a > b
	case CmpLess:
		return a < b
	}
	return false
}

func compareBytes(a []byte, r CompareResult, b []byte) bool {
	c := bytes.Compare(a, b)
	switch r {
	case CmpEqual:
		return c == 0
	case CmpNotEqual:
		return c != 0
	case CmpGreater:
		return c > 0
	case CmpLess:
		return c < 0
	}
	return false
}
