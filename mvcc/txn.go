package mvcc

// CompareTarget 是事务条件（If）的比较目标。
type CompareTarget int

const (
	// CompareVersion 比较键的 Version（当前代数内的修改计数）。
	CompareVersion CompareTarget = iota
	// CompareCreate 比较键的 CreateRevision。
	CompareCreate
	// CompareMod 比较键的 ModRevision。
	CompareMod
	// CompareValue 比较键的当前值（字符串相等/不等）。
	CompareValue
	// CompareLease 比较键绑定的租约 ID。
	CompareLease
)

// CompareOp 是比较运算符。
type CompareOp int

const (
	// OpEqual 相等。
	OpEqual CompareOp = iota
	// OpGreater 大于。
	OpGreater
	// OpLess 小于。
	OpLess
	// OpNotEqual 不相等（数值与值比较均支持）。
	OpNotEqual
)

// Compare 是事务条件，模仿 etcd 的 Compare 结构。
type Compare struct {
	Target CompareTarget
	Op     CompareOp
	Key    []byte
	// IntVal 用于 Version/Create/Mod/Lease 数值比较。
	IntVal int64
	// StrVal 用于 Value 字符串比较。
	StrVal []byte
}

// CmpVersion 构造 Version 比较条件。
func CmpVersion(key []byte, op CompareOp, val int64) Compare {
	return Compare{Target: CompareVersion, Op: op, Key: key, IntVal: val}
}

// CmpCreate 构造 CreateRevision 比较条件。
func CmpCreate(key []byte, op CompareOp, val int64) Compare {
	return Compare{Target: CompareCreate, Op: op, Key: key, IntVal: val}
}

// CmpMod 构造 ModRevision 比较条件。
func CmpMod(key []byte, op CompareOp, val int64) Compare {
	return Compare{Target: CompareMod, Op: op, Key: key, IntVal: val}
}

// CmpValue 构造键值相等/不等条件。
func CmpValue(key []byte, op CompareOp, val []byte) Compare {
	return Compare{Target: CompareValue, Op: op, Key: key, StrVal: val}
}

// CmpLease 构造租约 ID 比较条件。
func CmpLease(key []byte, op CompareOp, val int64) Compare {
	return Compare{Target: CompareLease, Op: op, Key: key, IntVal: val}
}

// OpType 是事务内操作类型。
type OpType int

const (
	// OpPut 写入。
	OpPut OpType = iota
	// OpDelete 单键删除。
	OpDelete
	// OpDeleteRange 区间删除。
	OpDeleteRange
)

// Op 是事务分支中的单个操作；同一事务内多次修改共享 Main、递增 Sub。
type Op struct {
	Type     OpType
	Key      []byte
	Value    []byte
	RangeEnd []byte
	Lease    int64
}

// NewPutOp 构造事务内写入操作。
func NewPutOp(key, value []byte, leaseID int64) Op {
	return Op{Type: OpPut, Key: key, Value: value, Lease: leaseID}
}

// NewDeleteOp 构造事务内单键删除操作。
func NewDeleteOp(key []byte) Op {
	return Op{Type: OpDelete, Key: key}
}

// NewDeleteRangeOp 构造事务内区间删除操作。
func NewDeleteRangeOp(key, rangeEnd []byte) Op {
	return Op{Type: OpDeleteRange, Key: key, RangeEnd: rangeEnd}
}

// TxnResponse 是事务执行结果。
type TxnResponse struct {
	Header Header
	// Succeeded 为 true 表示 If 全部成立、执行了 Then；否则执行了 Else。
	Succeeded bool
	// Events 实际生效分支产生的全部事件，按 (Main, Sub) 有序。
	Events []*Event
}

func compareInt(op CompareOp, got, want int64) bool {
	switch op {
	case OpEqual:
		return got == want
	case OpNotEqual:
		return got != want
	case OpGreater:
		return got > want
	case OpLess:
		return got < want
	}
	return false
}

// check 评估单个条件；键不存在时其数值字段视为 0。
func (e *Engine) check(cmp Compare, bound Revision) bool {
	mod, created, version, err := e.index.Get(cmp.Key, bound)
	switch cmp.Target {
	case CompareValue:
		var got []byte
		if err == nil {
			if rec := e.backend[mod]; rec != nil && !rec.tomb {
				got = rec.value
			}
		}
		eq := string(got) == string(cmp.StrVal)
		if cmp.Op == OpNotEqual {
			return !eq
		}
		return eq
	case CompareVersion:
		if err != nil {
			version = 0
		}
		return compareInt(cmp.Op, version, cmp.IntVal)
	case CompareCreate:
		val := int64(0)
		if err == nil {
			val = created.Main
		}
		return compareInt(cmp.Op, val, cmp.IntVal)
	case CompareMod:
		val := int64(0)
		if err == nil {
			val = mod.Main
		}
		return compareInt(cmp.Op, val, cmp.IntVal)
	case CompareLease:
		val := int64(0)
		if err == nil {
			if rec := e.backend[mod]; rec != nil && !rec.tomb {
				val = rec.lease
			}
		}
		return compareInt(cmp.Op, val, cmp.IntVal)
	}
	return false
}

// apply 在当前事务内依次执行分支操作。调用方持有 mu。
func (e *Engine) apply(ops []Op) ([]*Event, error) {
	var events []*Event
	for _, op := range ops {
		switch op.Type {
		case OpPut:
			ev, err := e.internalPut(op.Key, op.Value, op.Lease)
			if err != nil {
				return nil, err
			}
			events = append(events, ev)
		case OpDelete:
			if ev, ok := e.internalDelete(op.Key); ok {
				events = append(events, ev)
			}
		case OpDeleteRange:
			before := Revision{Main: e.main - 1, Sub: 1<<63 - 1}
			items := e.index.RangeKeys(op.Key, op.RangeEnd, before)
			for _, item := range items {
				if ev, ok := e.internalDelete(item.key); ok {
					events = append(events, ev)
				}
			}
		default:
			return nil, ErrInvalidOp
		}
	}
	return events, nil
}

// Txn 原子执行条件事务：If 全部成立时执行 Then，否则执行 Else。
//
// 整个事务只分配一个 Main，分支内每次修改递增 Sub；分支没有产生任何实际
// 修改时不会推进版本号。
func (e *Engine) Txn(ifs []Compare, thenOps, elseOps []Op) (*TxnResponse, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	bound := Revision{Main: e.main, Sub: 1<<63 - 1}
	succeeded := true
	for _, cmp := range ifs {
		if !e.check(cmp, bound) {
			succeeded = false
			break
		}
	}
	chosen := elseOps
	if succeeded {
		chosen = thenOps
	}
	e.beginBatch()
	events, err := e.apply(chosen)
	if err != nil {
		e.rollbackBatch()
		return nil, err
	}
	e.commit(events)
	return &TxnResponse{
		Header:    e.headerLocked(),
		Succeeded: succeeded,
		Events:    events,
	}, nil
}
