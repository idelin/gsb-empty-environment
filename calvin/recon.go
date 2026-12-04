package calvin

import (
	"sort"
	"sync"
)

// ReconReader 是侦察阶段提供给 [ReconSpec.Recon] 的只读视图。
//
// 视图基于批次开始时各分区的确定性快照，不持有任何锁。所有侦察读到的
// 键及其版本都会被框架自动记录，锁内复核阶段据此判断事务是否需要
// 确定性中止。ReconReader 可被任意分区的侦察过程安全并发读取。
type ReconReader struct {
	snapshot map[string]kvEntry

	mu      sync.Mutex
	touched map[string]uint64
}

// newReconReader 基于不可变快照构造侦察读取器。
func newReconReader(snapshot map[string]kvEntry) *ReconReader {
	return &ReconReader{
		snapshot: snapshot,
		touched:  make(map[string]uint64),
	}
}

// Get 读取一个键：键存在时返回值与版本，不存在时 value 为 nil、version 为 0。
// 每次读取都会把该键纳入复核集合（不存在的键以版本 0 纳入）。
func (r *ReconReader) Get(key string) (value []byte, version uint64, exists bool) {
	r.mu.Lock()
	defer r.mu.Unlock()

	entry, ok := r.snapshot[key]
	if ok {
		// 防御性拷贝，避免调用方修改底层快照字节。
		v := append([]byte(nil), entry.value...)
		r.touched[key] = entry.version
		return v, entry.version, true
	}
	r.touched[key] = 0
	return nil, 0, false
}

// Exists 仅判断键是否存在，同样会把该键纳入复核集合。
func (r *ReconReader) Exists(key string) bool {
	_, _, ok := r.Get(key)
	return ok
}

// touchedEntries 返回侦察阶段读过的 (键, 版本) 列表，按键升序。
func (r *ReconReader) touchedEntries() []ReadEntry {
	r.mu.Lock()
	defer r.mu.Unlock()

	keys := make([]string, 0, len(r.touched))
	for key := range r.touched {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	entries := make([]ReadEntry, 0, len(keys))
	for _, key := range keys {
		entries = append(entries, ReadEntry{Key: key, ReconVersion: r.touched[key]})
	}
	return entries
}
