package calvin

import "context"

// LockMode 是锁请求的模式。
type LockMode int

const (
	// ModeShared 是共享锁（S），多个事务可同时持有同一键的 S 锁。
	ModeShared LockMode = iota
	// ModeExclusive 是排他锁（X），同一时刻仅一个事务能持有，且与 S 互斥。
	ModeExclusive
)

// String 返回锁模式的可读名称。
func (m LockMode) String() string {
	switch m {
	case ModeShared:
		return "S"
	case ModeExclusive:
		return "X"
	default:
		return "?"
	}
}

// ReadEntry 是读集中的一个键，以及（仅侦察事务使用）侦察阶段观察到的版本。
// 对普通事务只需要填写 Key，ReconVersion 留空即可。
type ReadEntry struct {
	Key          string
	ReconVersion uint64
}

// DeterministicFunc 是事务的确定性存储过程。
//
// reads 是收齐后的全部读结果（本地读与跨分片广播读，按 Key 升序），
// absent 集合中的键表示该键不存在（值为 nil、版本为 0）。函数基于读取
// 结果纯函数式地产出写集：同一事务在任意副本上以相同 reads 调用，必须
// 产出完全相同的 writes，这是跨副本状态等价的基础。
type DeterministicFunc func(reads []KV, absent []string) (writes map[string][]byte, err error)

// BatchItem 是批次中的一个事务条目，具体类型只能是 [TxnSpec] 或 [ReconSpec]。
// 切片中的先后顺序即定序层赋予的全局全序，调用方必须保证各副本使用同一顺序。
type BatchItem interface {
	// batchItem 是密封方法，阻止包外实现该接口。
	batchItem()
}

// TxnSpec 是读写集预先已知的普通事务。
//
// ReadSet 中的键申请 S 锁，WriteSet 中的键申请 X 锁；同时出现在两个集合
// 中的键升级为 X 锁。两个集合内部都会被排序去重，因此调用方无需预先排序。
type TxnSpec struct {
	ID        string
	ReadSet   []string
	WriteSet  []string
	Procedure DeterministicFunc
}

func (TxnSpec) batchItem() {}

// ReconSpec 是读写集依赖动态查询的两阶段侦察事务。
//
// Recon 在批次起始的只读快照上运行，通过 [ReconReader] 自由读取键，并
// 基于读取结果返回写集；框架自动记录侦察读到的键及其版本。加锁后框架
// 复核这些版本，若任何键已被本批次中全局序号更早的事务修改，则事务在
// 所有副本上被确定性中止（[TxnResult.Aborted] 为 true），调用方应把该
// 事务重新放入后续批次重定序。
type ReconSpec struct {
	ID    string
	Recon func(ctx context.Context, reader *ReconReader) (writes map[string][]byte, err error)
	// Procedure 可选：为空时直接提交 Recon 返回的写集（读结果仍然可用）。
	Procedure DeterministicFunc
}

func (ReconSpec) batchItem() {}

// KV 是一个键值读结果，Version 为该键当前的单调递增版本（不存在时为 0）。
type KV struct {
	Key     string
	Value   []byte
	Version uint64
}

// TxnResult 是单个事务执行完毕后的结果，顺序与传入 RunBatch 的条目一一对应。
type TxnResult struct {
	ID      string
	Aborted bool
	// AbortReason 在确定性中止时给出原因。
	AbortReason string
	// Error 保存存储过程返回的错误或 panic 恢复信息；中止事务该字段为空。
	Error error
	// AppliedWrites 是实际落盘的写集（中止或纯读事务为 nil）。
	AppliedWrites map[string][]byte
}
