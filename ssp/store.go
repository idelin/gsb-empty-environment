package ssp

import (
	"fmt"
	"sync"
)

// VersionStore 是仅追加（append-only）的参数更新日志与版本向量汇总器。
//
// 所有 Update 一旦追加即不可变；Snapshot 按 SSP 可见性边界过滤日志，
// 并按全局提交顺序把 Delta 折叠到初始参数上。Coordinator 持有其引用，
// 并在同一把协调锁内串行化追加与快照构造，从而保证线性一致的版本视图。
type VersionStore struct {
	mu      sync.RWMutex
	initial []float64
	dim     int
	log     []Update
}

// NewVersionStore 创建参数维度为 len(initial) 的存储；initial 为初始参数。
// 传 nil 时维度由第一条 Update 的 Delta 长度推断，初始参数为全零。
func NewVersionStore(initial []float64) *VersionStore {
	return &VersionStore{
		initial: append([]float64(nil), initial...),
		dim:     len(initial),
	}
}

// Dim 返回参数向量维度。
func (s *VersionStore) Dim() int {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.dim
}

// Len 返回已提交更新条数。
func (s *VersionStore) Len() int {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return len(s.log)
}

// Append 追加一条更新并分配全局 Seq（从 1 开始）。Delta 会被拷贝，
// 调用方之后修改原切片不影响存储。维度不一致或空增量返回错误。
func (s *VersionStore) Append(update Update) (uint64, error) {
	if len(update.Delta) == 0 {
		return 0, ErrEmptyDelta
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.dim == 0 {
		s.dim = len(update.Delta)
		s.initial = make([]float64, s.dim)
	}
	if len(update.Delta) != s.dim {
		return 0, fmt.Errorf("%w: worker=%s clock=%d delta=%d want=%d",
			ErrDimensionMismatch, update.Worker, update.Clock, len(update.Delta), s.dim)
	}
	update.Seq = uint64(len(s.log) + 1)
	update.Delta = append([]float64(nil), update.Delta...)
	s.log = append(s.log, update)
	return update.Seq, nil
}

// AllUpdates 返回全部已提交更新的深拷贝（Delta 一并拷贝），按 Seq 升序。
func (s *VersionStore) AllUpdates() []Update {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make([]Update, len(s.log))
	for i, update := range s.log {
		update.Delta = append([]float64(nil), update.Delta...)
		out[i] = update
	}
	return out
}

// GlobalVersionVector 汇总日志中每个 Worker 的最高时钟水位。
func (s *VersionStore) GlobalVersionVector() VersionVector {
	s.mu.RLock()
	defer s.mu.RUnlock()
	vv := NewVersionVector()
	for _, update := range s.log {
		vv.Set(update.Worker, update.Clock)
	}
	return vv
}

// Snapshot 按严格 SSP 可见性规则为 reader 在读取步 step、陈旧度 s 下构造视图：
// cutoff = step - s - 1；纳入 Clock <= cutoff 的全部更新以及 reader 自身的
// 全部更新。返回的 Snapshot.MinClock 由 Coordinator 填充。
func (s *VersionStore) Snapshot(reader string, step, staleness int64) *Snapshot {
	cutoff := step - staleness - 1

	s.mu.RLock()
	defer s.mu.RUnlock()

	snap := &Snapshot{
		Reader:        reader,
		ReadStep:      step,
		Staleness:     staleness,
		Cutoff:        cutoff,
		CommitSeq:     uint64(len(s.log)),
		VersionVector: NewVersionVector(),
		Updates:       make([]Update, 0),
		Values:        append([]float64(nil), s.initial...),
	}

	for _, update := range s.log {
		if update.Clock > cutoff && update.Worker != reader {
			continue
		}
		copied := update
		copied.Delta = append([]float64(nil), update.Delta...)
		snap.Updates = append(snap.Updates, copied)
		snap.VersionVector.Set(update.Worker, update.Clock)
		for i, delta := range update.Delta {
			snap.Values[i] += delta
		}
	}
	return snap
}

// AggregateDeltas 把 updates 按给定顺序折叠到 initial 上，返回新的参数向量。
// 供需要按版本向量自行汇总梯度的调用方使用。
func AggregateDeltas(initial []float64, updates []Update) []float64 {
	values := append([]float64(nil), initial...)
	for _, update := range updates {
		if len(values) == 0 {
			values = make([]float64, len(update.Delta))
		}
		for i, delta := range update.Delta {
			values[i] += delta
		}
	}
	return values
}
