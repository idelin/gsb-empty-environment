// Package ssp 实现有界陈旧同步（Stale Synchronous Parallel, SSP）的
// 参数版本与陈旧度协调控制面。
//
// 每个活跃 Worker 维护本地时钟 c_w（当前进入的训练步），协调器维护
// min_clock = min 所有活跃 Worker 的 c_w。Worker 请求读取参数步 c 时：
//
//	c - min_clock > s   -> 阻塞，直到最慢 Worker 推进或被摘除
//	c - min_clock <= s   -> 放行，并返回满足读可见性边界的参数快照
//
// 读可见性语义由截止步 cutoff = c - s - 1 给出：快照包含
//   - 所有时钟 <= cutoff 的全部已提交更新（SSP 闸门保证它们已全局提交）；
//   - 读取方 Worker 自身此前提交的全部更新（read-your-writes）。
//
// 包仅使用 Go 标准库，核心类型为 Coordinator / Worker / VersionStore /
// VersionVector / HealthMonitor，时间源通过 Clock 接口注入，便于用虚拟时钟
// 确定性地驱动掉队节点超时隔离测试。
//
// 分片约定：一个 Coordinator 实例协调一个参数分片（或一整段参数向量）的
// 版本与陈旧度；多个参数分片可各持一个 Coordinator，Worker 按分片分别
// Join/Read/Commit，闸门与可见性边界在每个分片内独立成立。
package ssp

import (
	"sync"
	"time"
)

// Clock 是协调器与健康检查共享的逻辑时间源。生产环境使用 RealClock，
// 确定性测试使用 FakeClock。
type Clock interface {
	Now() time.Time
}

// RealClock 返回系统墙钟时间。
type RealClock struct{}

// Now 实现 Clock。
func (RealClock) Now() time.Time { return time.Now() }

// FakeClock 是并发安全的虚拟时钟，时间只能由测试显式推进。
type FakeClock struct {
	mu sync.Mutex
	t  time.Time
}

// NewFakeClock 在给定初始时间创建虚拟时钟。
func NewFakeClock(start time.Time) *FakeClock {
	return &FakeClock{t: start}
}

// Now 返回当前虚拟时间。
func (c *FakeClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.t
}

// Advance 将虚拟时间向前推进 d 并返回推进后的时间。
func (c *FakeClock) Advance(d time.Duration) time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.t = c.t.Add(d)
	return c.t
}

// Set 直接设置虚拟时间。
func (c *FakeClock) Set(t time.Time) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.t = t
}
