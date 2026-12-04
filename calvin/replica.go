package calvin

import (
	"hash/fnv"
	"sync"
)

// kvEntry 是分区存储中的一个键值条目，version 在每次写入时单调递增。
type kvEntry struct {
	value   []byte
	version uint64
}

// partition 是一个分片：自带锁管理器、KV 存储与存储级读写互斥保护。
type partition struct {
	id    int
	store map[string]kvEntry
	// storeMu 仅保护 map 的并发访问；事务间的冲突正确性由 LockManager 保证。
	storeMu sync.RWMutex
	locks   *LockManager
}

// effectiveSpec 是批次条目经过预处理（含侦察展开）后的内部执行规格。
type effectiveSpec struct {
	id          string
	reads       []ReadEntry // 已排序去重，ReconVersion 仅侦察事务非零
	writes      []string    // 已排序去重
	writeValues map[string][]byte
	procedure   DeterministicFunc
	isRecon     bool
	reconAbort  bool
	abortReason string
}

// txnRuntime 承载一个事务在整个批次执行期的运行时状态。
type txnRuntime struct {
	spec       *effectiveSpec
	readOwners map[string]int // 每个读键的读属分区
	partitions []int          // 参与分区（读属 ∪ 写属），升序

	// collected 聚合来自各读属分片的读结果，按 Key 索引。
	collectedMu sync.Mutex
	collected   map[string]KV
	expected    int // 期望收到的读消息条数（等于读集大小）
	readyCh     chan struct{}
	readyOnce   sync.Once

	result TxnResult
}

// Replica 是一个独立的 Calvin 副本：包含若干分区、本地网络与确定性调度器。
type Replica struct {
	numPartitions int
	partitions    []*partition
	net           Network
	hash          func(key string) int
}

// NewReplica 创建一个含 numPartitions 个分片的副本。
// net 通常为各副本独立种子的 SimNetwork；hash 为 nil 时使用 FNV-1a 分片。
func NewReplica(numPartitions int, net Network, hash func(key string) int) *Replica {
	if numPartitions <= 0 {
		panic("calvin: NewReplica requires at least one partition")
	}
	r := &Replica{
		numPartitions: numPartitions,
		partitions:    make([]*partition, numPartitions),
		net:           net,
	}
	if hash != nil {
		r.hash = hash
	} else {
		r.hash = func(key string) int {
			h := fnv.New32a()
			_, _ = h.Write([]byte(key))
			return int(h.Sum32()) % numPartitions
		}
	}
	for i := 0; i < numPartitions; i++ {
		r.partitions[i] = &partition{
			id:    i,
			store: make(map[string]kvEntry),
			locks: NewLockManager(),
		}
	}
	return r
}

// PartitionOf 返回键所在的分片编号。
func (r *Replica) PartitionOf(key string) int {
	p := r.hash(key)
	if p < 0 {
		p = -p
	}
	return p % r.numPartitions
}

// Seed 在分片本地预置一个键的初始值，版本从 1 开始。已存在的键会被覆盖。
func (r *Replica) Seed(key string, value []byte) {
	p := r.partitions[r.PartitionOf(key)]
	p.storeMu.Lock()
	p.store[key] = kvEntry{value: append([]byte(nil), value...), version: 1}
	p.storeMu.Unlock()
}

// Get 返回某键的当前值与版本（不存在时 version 为 0、exists 为 false）。
func (r *Replica) Get(key string) (value []byte, version uint64, exists bool) {
	p := r.partitions[r.PartitionOf(key)]
	p.storeMu.RLock()
	entry, ok := p.store[key]
	p.storeMu.RUnlock()
	if !ok {
		return nil, 0, false
	}
	return append([]byte(nil), entry.value...), entry.version, true
}

// batchSnapshot 收集批次起始时刻全副本的不可变快照。
func (r *Replica) batchSnapshot() map[string]kvEntry {
	snap := make(map[string]kvEntry)
	for _, p := range r.partitions {
		p.storeMu.RLock()
		for key, entry := range p.store {
			snap[key] = kvEntry{
				value:   append([]byte(nil), entry.value...),
				version: entry.version,
			}
		}
		p.storeMu.RUnlock()
	}
	return snap
}
