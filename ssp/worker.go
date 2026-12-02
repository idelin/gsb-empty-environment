package ssp

import "context"

// Worker 是某个已注册 Worker 在协调器上的句柄。同一 Worker 的步骤协议
// （Read -> Commit -> 下一步 Read）应由单一执行流驱动；句柄本身的方法
// 可被并发调用，协调器内部全部加锁。
type Worker struct {
	coord *Coordinator
	id    string
}

// ID 返回 Worker 标识。
func (w *Worker) ID() string { return w.id }

// Read 请求读取参数步 step，语义见 Coordinator.Read。
func (w *Worker) Read(ctx context.Context, step int64) (*Snapshot, error) {
	return w.coord.Read(ctx, w.id, step)
}

// Commit 提交当前步的梯度增量，语义见 Coordinator.Commit。
func (w *Worker) Commit(step int64, delta []float64) error {
	return w.coord.Commit(w.id, step, delta)
}

// Heartbeat 刷新活跃时间。
func (w *Worker) Heartbeat() error { return w.coord.Heartbeat(w.id) }

// Leave 优雅退出。
func (w *Worker) Leave() error { return w.coord.Leave(w.id) }

// Evict 由外部（如健康检查）强制摘除本 Worker。
func (w *Worker) Evict(reason error) (bool, error) {
	return w.coord.Evict(w.id, reason)
}

// Clock 返回该 Worker 已宣告的本地时钟 c_w。
func (w *Worker) Clock() (int64, error) { return w.coord.WorkerClock(w.id) }

// MinClock 返回协调器当前全局最慢时钟 min_clock。
func (w *Worker) MinClock() int64 { return w.coord.MinClock() }
