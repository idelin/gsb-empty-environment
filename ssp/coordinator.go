package ssp

import (
	"context"
	"errors"
	"fmt"
	"sort"
	"sync"
	"time"
)

// Options 配置 Coordinator。
type Options struct {
	// Staleness 是允许的最大时钟领先 s：c - min_clock > Staleness 时 Read 阻塞。
	// 必须 >= 0；0 表示接近 BSP 的严格逐拍同步。
	Staleness int64

	// Clock 是时间源，nil 时使用 RealClock。测试可注入 FakeClock。
	Clock Clock

	// Initial 是参数初始向量；nil 表示维度由首条更新推断的零向量。
	Initial []float64
}

func (o Options) normalized() Options {
	if o.Staleness < 0 {
		o.Staleness = 0
	}
	if o.Clock == nil {
		o.Clock = RealClock{}
	}
	return o
}

// WorkerStatus 是 Worker 状态的只读快照，供健康检查与观测使用。
type WorkerStatus struct {
	ID       string
	Clock    int64
	Active   bool
	LastSeen time.Time
	Reason   error
	// Waiting 是该 Worker 当前阻塞在 Read 闸门上的调用数。
	Waiting int
}

type workerState struct {
	id       string
	clock    int64
	active   bool
	lastSeen time.Time
	reason   error
	waiting  int
}

// Coordinator 是 SSP 控制面的核心：维护活跃 Worker 时钟、全局 min_clock、
// 阻塞 Read 的广播唤醒，以及版本存储。
//
// 锁序约定：任何同时持有 Coordinator.mu 与 VersionStore 锁的路径都先获取
// Coordinator.mu（Read/Commit 均在持有 mu 时调用 store），不存在反向获取，
// 因此不会产生锁环。等待中的 Read 会释放 mu，靠广播通道世代唤醒，无丢唤醒。
type Coordinator struct {
	opts  Options
	store *VersionStore

	mu      sync.Mutex
	workers map[string]*workerState
	min     int64
	waiters int
	wake    chan struct{}
}

// NewCoordinator 创建 SSP 协调器。
func NewCoordinator(opts Options) *Coordinator {
	normalized := opts.normalized()
	return &Coordinator{
		opts:    normalized,
		store:   NewVersionStore(normalized.Initial),
		workers: make(map[string]*workerState),
		wake:    make(chan struct{}),
	}
}

// Staleness 返回配置的陈旧度上界 s。
func (c *Coordinator) Staleness() int64 { return c.opts.Staleness }

// Clock 返回协调器使用的时间源。
func (c *Coordinator) Clock() Clock { return c.opts.Clock }

// Store 返回底层版本存储（可用于独立复核与版本向量汇总）。
func (c *Coordinator) Store() *VersionStore { return c.store }

// Join 注册一个新活跃 Worker，本地时钟初始为 0。同一 ID 若已活跃返回
// ErrAlreadyJoined；若该 ID 曾被摘除/退出，则以新成员身份重新激活。
// 加入后立即重算 min_clock 并广播，使所有等待者重新评估闸门。
func (c *Coordinator) Join(id string) (*Worker, error) {
	return c.JoinAt(id, 0)
}

// JoinAt 与 Join 相同，但显式指定初始本地时钟（例如扩缩容时让新节点
// 从参数服务器当前水位起步）。
func (c *Coordinator) JoinAt(id string, initialClock int64) (*Worker, error) {
	if id == "" {
		return nil, errors.New("ssp: worker id must not be empty")
	}
	if initialClock < 0 {
		return nil, fmt.Errorf("ssp: initial clock must be >= 0, got %d", initialClock)
	}

	c.mu.Lock()
	defer c.mu.Unlock()
	if existing, ok := c.workers[id]; ok && existing.active {
		return nil, fmt.Errorf("%w: %s", ErrAlreadyJoined, id)
	}

	c.workers[id] = &workerState{
		id:       id,
		clock:    initialClock,
		active:   true,
		lastSeen: c.opts.Clock.Now(),
	}
	c.recomputeMinLocked()
	c.broadcastLocked()
	return &Worker{coord: c, id: id}, nil
}

// Leave 是 Worker 的优雅退出：标记非活跃、重算 min_clock 并广播唤醒。
// 对已不活跃的 ID 调用是幂等的；未注册返回 ErrWorkerNotFound。
func (c *Coordinator) Leave(id string) error {
	c.mu.Lock()
	defer c.mu.Unlock()

	st, ok := c.workers[id]
	if !ok {
		return fmt.Errorf("%w: %s", ErrWorkerNotFound, id)
	}
	if !st.active {
		return nil
	}
	st.active = false
	st.reason = ErrWorkerLeft
	c.recomputeMinLocked()
	c.broadcastLocked()
	return nil
}

// Evict 强制摘除 Worker（健康检查超时、故障摘除等），记录原因并重算
// min_clock、广播唤醒所有被该最慢节点阻塞的 Read。返回值 reported 表示
// 本次调用是否真的把一个活跃 Worker 摘除。
func (c *Coordinator) Evict(id string, reason error) (bool, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	st, ok := c.workers[id]
	if !ok {
		return false, fmt.Errorf("%w: %s", ErrWorkerNotFound, id)
	}
	if !st.active {
		return false, nil
	}
	if reason == nil {
		reason = ErrEvicted
	}
	st.active = false
	st.reason = reason
	c.recomputeMinLocked()
	c.broadcastLocked()
	return true, nil
}

// MinClock 返回当前所有活跃 Worker 本地时钟的最小值 min_clock。
// 无活跃 Worker 时返回 0。
func (c *Coordinator) MinClock() int64 {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.min
}

// ActiveWorkers 返回活跃 Worker ID 的有序列表。
func (c *Coordinator) ActiveWorkers() []string {
	c.mu.Lock()
	defer c.mu.Unlock()
	ids := make([]string, 0, len(c.workers))
	for id, st := range c.workers {
		if st.active {
			ids = append(ids, id)
		}
	}
	sort.Strings(ids)
	return ids
}

// WorkerStatus 返回指定 Worker 的状态快照。
func (c *Coordinator) WorkerStatus(id string) (WorkerStatus, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	st, ok := c.workers[id]
	if !ok {
		return WorkerStatus{}, false
	}
	return WorkerStatus{
		ID:       st.id,
		Clock:    st.clock,
		Active:   st.active,
		LastSeen: st.lastSeen,
		Reason:   st.reason,
		Waiting:  st.waiting,
	}, true
}

// WorkerClock 返回 Worker 已宣告的本地时钟。
func (c *Coordinator) WorkerClock(id string) (int64, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	st, ok := c.workers[id]
	if !ok {
		return 0, fmt.Errorf("%w: %s", ErrWorkerNotFound, id)
	}
	return st.clock, nil
}

// WaiterCount 返回当前阻塞在 Read 闸门上的调用数（观测与测试同步用）。
func (c *Coordinator) WaiterCount() int {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.waiters
}

// Read 是 SSP 读入口：宣告 Worker 在 step 步的本地时钟 c_w=step，
// 然后执行闸门 c - min_clock <= s；不满足则阻塞，直到一次广播表明
// min_clock 推进或该 Worker/最慢节点被摘除，或 ctx 取消。
//
// 放行后返回满足可见性边界的不可变快照。
func (c *Coordinator) Read(ctx context.Context, id string, step int64) (*Snapshot, error) {
	if ctx == nil {
		ctx = context.Background()
	}
	if err := ctx.Err(); err != nil {
		return nil, err
	}

	c.mu.Lock()
	st, err := c.enterLocked(id, step)
	if err != nil {
		c.mu.Unlock()
		return nil, err
	}

	for step-c.min > c.opts.Staleness {
		st.waiting++
		c.waiters++
		wake := c.wake
		c.mu.Unlock()

		select {
		case <-wake:
		case <-ctx.Done():
			c.mu.Lock()
			st.waiting--
			c.waiters--
			c.mu.Unlock()
			return nil, ctx.Err()
		}

		c.mu.Lock()
		c.waiters--
		// 绑定本次 Read 登记的状态实例：若 ID 被摘除后以新化身重新 Join，
		// map 中的指针已更换，旧 Read 必须按失效处理，不能作用于新成员。
		if current := c.workers[id]; current != st || !st.active {
			reason := st.reason
			c.mu.Unlock()
			return nil, inactiveError(id, reason)
		}
	}

	snap := c.store.Snapshot(id, step, c.opts.Staleness)
	snap.MinClock = c.min
	c.mu.Unlock()
	return snap, nil
}

// Commit 提交 Worker 在其当前 Read 时钟步上的梯度增量。提交不经过闸门、
// 永不阻塞，因此不会与 Read 形成循环等待；提交成功后更新活跃时间。
func (c *Coordinator) Commit(id string, step int64, delta []float64) error {
	c.mu.Lock()
	defer c.mu.Unlock()

	st, ok := c.workers[id]
	if !ok {
		return fmt.Errorf("%w: %s", ErrWorkerNotFound, id)
	}
	if !st.active {
		return inactiveError(id, st.reason)
	}
	if step != st.clock {
		return fmt.Errorf("%w: worker=%s current_clock=%d commit_step=%d",
			ErrStepMismatch, id, st.clock, step)
	}

	st.lastSeen = c.opts.Clock.Now()
	_, err := c.store.Append(Update{Worker: id, Clock: step, Delta: delta})
	return err
}

// Heartbeat 仅刷新 Worker 的活跃时间，用于健康检查续约（Worker 可能正在
// 计算或等待而尚未进入下一步 Read）。
func (c *Coordinator) Heartbeat(id string) error {
	c.mu.Lock()
	defer c.mu.Unlock()

	st, ok := c.workers[id]
	if !ok {
		return fmt.Errorf("%w: %s", ErrWorkerNotFound, id)
	}
	if !st.active {
		return inactiveError(id, st.reason)
	}
	st.lastSeen = c.opts.Clock.Now()
	return nil
}

// enterLocked 校验请求并把 Worker 本地时钟推进到 step，随后重算 min 并广播。
// 返回该 Worker 的状态指针供 Read 绑定化身。必须持有 c.mu。注意：阻塞中的
// 快节点也会先宣告其目标时钟，这使得最慢节点推进后 min_clock 一定能越过
// 唤醒阈值，避免自引用死锁。
func (c *Coordinator) enterLocked(id string, step int64) (*workerState, error) {
	st, ok := c.workers[id]
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrWorkerNotFound, id)
	}
	if !st.active {
		return nil, inactiveError(id, st.reason)
	}
	if step < st.clock {
		return nil, fmt.Errorf("%w: worker=%s announced_clock=%d requested_step=%d",
			ErrClockRegression, id, st.clock, step)
	}

	st.clock = step
	st.lastSeen = c.opts.Clock.Now()
	c.recomputeMinLocked()
	c.broadcastLocked()
	return st, nil
}

// recomputeMinLocked 从所有活跃 Worker 的时钟重算 min_clock。
// 必须持有 c.mu。
func (c *Coordinator) recomputeMinLocked() {
	min := int64(0)
	have := false
	for _, st := range c.workers {
		if !st.active {
			continue
		}
		if !have || st.clock < min {
			min = st.clock
			have = true
		}
	}
	c.min = min
}

// broadcastLocked 关闭当前唤醒世代并创建新世代，所有等待该世代的 Read 都会
// 被唤醒并在重新加锁后复核条件。必须持有 c.mu。
func (c *Coordinator) broadcastLocked() {
	close(c.wake)
	c.wake = make(chan struct{})
}

func inactiveError(id string, reason error) error {
	if reason != nil {
		return fmt.Errorf("%w: worker=%s cause=%w", ErrWorkerInactive, id, reason)
	}
	return fmt.Errorf("%w: worker=%s", ErrWorkerInactive, id)
}
