package ssp

import (
	"fmt"
	"sort"
	"strings"
)

// VersionVector 是按 Worker 标识汇总的版本向量：
// VersionVector[w] 表示参数版本中已纳入 Worker w 的最高时钟步。
// 它用于梯度更新的版本汇总、快照可见性描述与动态成员变更后的水位比较。
type VersionVector map[string]int64

// NewVersionVector 创建空版本向量。
func NewVersionVector() VersionVector {
	return make(VersionVector)
}

// Clone 返回版本向量的深拷贝。
func (v VersionVector) Clone() VersionVector {
	out := make(VersionVector, len(v))
	for worker, clock := range v {
		out[worker] = clock
	}
	return out
}

// Get 返回 Worker w 已纳入的最高时钟；不存在时返回 0。
func (v VersionVector) Get(worker string) int64 {
	return v[worker]
}

// Has 报告是否包含该 Worker 的任何版本记录。
func (v VersionVector) Has(worker string) bool {
	_, ok := v[worker]
	return ok
}

// Set 将 Worker w 的水位提升到 clock（取最大值）。
func (v VersionVector) Set(worker string, clock int64) {
	current, exists := v[worker]
	if !exists || clock > current {
		v[worker] = clock
	}
}

// Merge 将 other 中每个 Worker 的水位按最大值合并进 v（版本向量汇总）。
func (v VersionVector) Merge(other VersionVector) {
	for worker, clock := range other {
		v.Set(worker, clock)
	}
}

// Equal 报告两个版本向量是否逐 Worker 相等。
func (v VersionVector) Equal(other VersionVector) bool {
	if len(v) != len(other) {
		return false
	}
	for worker, clock := range v {
		if other[worker] != clock {
			return false
		}
	}
	return true
}

// String 返回按 Worker 名排序的确定性表示，便于日志与断言。
func (v VersionVector) String() string {
	workers := make([]string, 0, len(v))
	for worker := range v {
		workers = append(workers, worker)
	}
	sort.Strings(workers)
	parts := make([]string, 0, len(workers))
	for _, worker := range workers {
		parts = append(parts, fmt.Sprintf("%s@%d", worker, v[worker]))
	}
	return "{" + strings.Join(parts, ",") + "}"
}
