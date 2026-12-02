package ssp

import (
	"errors"
	"strconv"
)

// 协调过程中可被 errors.Is / errors.As 识别的哨兵错误。
var (
	// ErrWorkerNotFound 表示操作的 Worker 未在协调器注册。
	ErrWorkerNotFound = errors.New("ssp: worker not registered")

	// ErrWorkerInactive 表示 Worker 已主动退出或被健康检查摘除。
	ErrWorkerInactive = errors.New("ssp: worker is inactive (left or evicted)")

	// ErrWorkerLeft 是 Worker  graceful 退出时记录的摘除原因。
	ErrWorkerLeft = errors.New("ssp: worker left gracefully")

	// ErrEvicted 是未指定原因时的默认摘除原因。
	ErrEvicted = errors.New("ssp: worker evicted")

	// ErrStragglerTimeout 表示虚拟/真实时钟驱动的掉队超时隔离。
	ErrStragglerTimeout = errors.New("ssp: straggler isolated by health timeout")

	// ErrAlreadyJoined 表示同一 Worker ID 仍处于活跃状态时重复 Join。
	ErrAlreadyJoined = errors.New("ssp: worker already active")

	// ErrClockRegression 表示请求步小于该 Worker 已宣告的本地时钟。
	ErrClockRegression = errors.New("ssp: worker local clock regressed")

	// ErrStepMismatch 表示提交的时钟步与当前 Read 宣告的时钟不一致。
	ErrStepMismatch = errors.New("ssp: commit step does not match current read clock")

	// ErrDimensionMismatch 表示梯度/参数向量维度与已登记维度不一致。
	ErrDimensionMismatch = errors.New("ssp: gradient dimension mismatch")

	// ErrEmptyDelta 表示提交了空梯度向量。
	ErrEmptyDelta = errors.New("ssp: empty gradient delta")
)

// Update 是单个 Worker 在某个时钟步提交的一条不可变参数增量
// （通常是已乘学习率的梯度 delta，即 theta <- theta + Delta）。
//
// Seq 是协调器内全局提交序号，按提交线性化顺序单调递增；
// Clock 是该更新所属的 Worker 时钟步 c_w；Worker 是提交者 ID。
type Update struct {
	Seq    uint64
	Worker string
	Clock  int64
	Delta  []float64
}

// Snapshot 是一次成功 Read 返回的参数版本视图。
//
// 可见集合严格满足：Updates 恰好包含
//   - 所有 Clock <= Cutoff（= ReadStep - Staleness - 1）的已提交更新；
//   - Reader 自身提交的全部更新（不论时钟）。
//
// Values 是按 Seq 顺序把 Updates 的 Delta 汇总到 Initial 上的参数向量；
// VersionVector 是该视图对应的版本向量；CommitSeq 是构造快照时日志的
// 全局提交水位，可用于在测试中独立复核可见集合的完整性。
type Snapshot struct {
	Reader        string
	ReadStep      int64
	Staleness     int64
	Cutoff        int64
	MinClock      int64
	CommitSeq     uint64
	VersionVector VersionVector
	Updates       []Update
	Values        []float64
}

// VisibleKeys 返回快照内更新的确定性标识列表（worker@clock），
// 顺序与提交顺序一致，主要用于断言与调试。
func (s *Snapshot) VisibleKeys() []string {
	keys := make([]string, 0, len(s.Updates))
	for _, update := range s.Updates {
		keys = append(keys, update.Worker+"@"+strconv.FormatInt(update.Clock, 10))
	}
	return keys
}
