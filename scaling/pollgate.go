package scaling

import "time"

// PollGate 按 PollingInterval 对轮询节拍做去抖：距上次被采纳的轮询节拍不足
// interval 时 Due 返回 false。调度循环可用它驱动“每个 PollingInterval 最多
// 执行一次 PollAll+Reconcile”，与状态机内的 CooldownPeriod 防抖形成两层保护。
type PollGate struct {
	interval time.Duration
	last     time.Time
	hasLast  bool
}

// NewPollGate 创建节拍门；interval<=0 时 Due 永远放行。
func NewPollGate(interval time.Duration) *PollGate {
	return &PollGate{interval: interval}
}

// Due 报告 now 是否到达下一个轮询节拍；放行时记录该节拍时间。
func (g *PollGate) Due(now time.Time) bool {
	if g.interval <= 0 || !g.hasLast || !now.Before(g.last.Add(g.interval)) {
		g.last = now
		g.hasLast = true
		return true
	}
	return false
}
