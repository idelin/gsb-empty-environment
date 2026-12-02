package ssp

import (
	"context"
	"fmt"
	"time"
)

// Eviction 描述一次健康检查触发的掉队隔离。
type Eviction struct {
	Worker string
	Reason error
	At     time.Time
}

// HealthMonitor 基于注入的 Clock 跟踪每个 Worker 的最近进展时间
// （Read/Commit/Heartbeat 都会刷新），并在虚拟时钟或真实时钟驱动下
// 超时摘除长时间无进展的掉队节点。摘除会重算 min_clock 并广播唤醒
// 被它阻塞的快节点，杜绝“慢节点卡死 -> 快节点永久等待”的死锁。
type HealthMonitor struct {
	coord   *Coordinator
	clock   Clock
	timeout time.Duration
}

// NewHealthMonitor 创建健康监视器。clock 传 nil 时复用协调器的时间源
// （测试中应传入与 Coordinator.Options.Clock 相同的 FakeClock）。
// timeout <= 0 时使用默认 5 秒。
func NewHealthMonitor(coord *Coordinator, clock Clock, timeout time.Duration) *HealthMonitor {
	if clock == nil {
		clock = coord.Clock()
	}
	if timeout <= 0 {
		timeout = 5 * time.Second
	}
	return &HealthMonitor{coord: coord, clock: clock, timeout: timeout}
}

// Timeout 返回配置的超时阈值。
func (h *HealthMonitor) Timeout() time.Duration { return h.timeout }

// Reap 执行一轮超时检查：对每个活跃 Worker，若距上次进展已超过 timeout，
// 则以包装 ErrStragglerTimeout 的原因 Evict，并返回本轮所有隔离记录。
// 该方法可由虚拟时钟测试显式驱动，也可由 Run 周期调用。
func (h *HealthMonitor) Reap() []Eviction {
	now := h.clock.Now()
	var evicted []Eviction

	for _, id := range h.coord.ActiveWorkers() {
		status, ok := h.coord.WorkerStatus(id)
		if !ok || !status.Active {
			continue
		}
		// 正在 Read 闸门上等待的 Worker 是存活的调用方；由 SSP 闸门性质，
		// 阻塞者不可能是全局最慢时钟根节点（它在宣告更高目标时钟后才被挡），
		// 真正需要隔离的是无在途 Read、停止进展的根慢节点。
		if status.Waiting > 0 {
			continue
		}
		age := now.Sub(status.LastSeen)
		if age <= h.timeout {
			continue
		}
		reason := fmt.Errorf("%w: worker=%s no progress for %s (timeout=%s)",
			ErrStragglerTimeout, id, age, h.timeout)
		reported, err := h.coord.Evict(id, reason)
		if err != nil || !reported {
			continue
		}
		evicted = append(evicted, Eviction{Worker: id, Reason: reason, At: now})
	}
	return evicted
}

// Run 按 interval 周期执行 Reap，直到 ctx 取消。interval <= 0 时取
// timeout/2（最小 1ms）。生产环境配合 RealClock 使用；虚拟时钟测试应直接
// 调用 Reap 以保证确定性。
func (h *HealthMonitor) Run(ctx context.Context, interval time.Duration) {
	if interval <= 0 {
		interval = h.timeout / 2
		if interval < time.Millisecond {
			interval = time.Millisecond
		}
	}
	ticker := time.NewTicker(interval)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
			h.Reap()
		}
	}
}
