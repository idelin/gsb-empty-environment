package calvin

import "sync"

// lockRequest 是某个事务在某个键上的一次锁请求。
type lockRequest struct {
	txnID string
	mode  LockMode
	// granted 在请求被授予时关闭，等待者通过 select 该通道感知授予。
	granted chan struct{}
}

// keyQueue 是单个键上的锁等待队列，严格按入队顺序排列。
type keyQueue struct {
	requests []*lockRequest
}

// LockManager 是单分片（分区）的确定性锁管理器。
//
// 所有键的锁请求必须按照定序层给出的全局全序入队。授予规则：
//
//   - 队首请求一定可以授予（队列空闲时）；
//   - 队首为 S 锁时，连续的 S 锁请求一并成组授予，直到遇到第一个 X 锁；
//   - X 锁之后的任何请求（包括 S 锁）都必须等待，S 锁绝不允许越过 X 锁；
//   - 仅持有 S 锁时到来的 X 请求排队等待，新到来的 S 请求排在 X 之后等待。
//
// 由于事务只按全局顺序入队、等待边总是从高序号事务指向低序号事务，
// 跨分区的全局等待图无环，因此系统不可能死锁。
type LockManager struct {
	mu     sync.Mutex
	queues map[string]*keyQueue
}

// NewLockManager 创建一个空的锁管理器。
func NewLockManager() *LockManager {
	return &LockManager{queues: make(map[string]*keyQueue)}
}

// Enqueue 按全局顺序为事务 txnID 在 key 上入队一把 mode 锁。
//
// 返回的通道在锁被授予时关闭。调用方必须保证同一 [LockManager] 上的
// Enqueue 调用顺序与事务的全局全序一致（Calvin 调度器在执行前统一入队）。
// 重复入队同一事务的同一键会被直接拒绝，返回 nil。
func (lm *LockManager) Enqueue(txnID, key string, mode LockMode) <-chan struct{} {
	lm.mu.Lock()
	defer lm.mu.Unlock()

	q := lm.queues[key]
	if q == nil {
		q = &keyQueue{}
		lm.queues[key] = q
	}
	for _, req := range q.requests {
		if req.txnID == txnID {
			return nil
		}
	}

	req := &lockRequest{
		txnID:   txnID,
		mode:    mode,
		granted: make(chan struct{}),
	}
	q.requests = append(q.requests, req)
	lm.grantLocked(q)
	return req.granted
}

// grantLocked 从队首开始授予所有当前可授予的请求。
// 调用方必须持有 lm.mu。
func (lm *LockManager) grantLocked(q *keyQueue) {
	if len(q.requests) == 0 {
		return
	}
	// 队首永远可授予：队列此前要么为空，要么前序持有者已释放并触发本函数。
	head := q.requests[0]
	lm.signal(head)

	if head.mode != ModeShared {
		// 队首是 X 锁：独占，后续请求一律等待（S 也不得越过 X）。
		return
	}

	// 队首是 S 锁：连续的 S 锁成组并发授予，遇到 X 立即停止。
	for i := 1; i < len(q.requests); i++ {
		req := q.requests[i]
		if req.mode != ModeShared {
			return
		}
		lm.signal(req)
	}
}

// signal 关闭授予通道，重复关闭受授予状态保护不会发生。
func (lm *LockManager) signal(req *lockRequest) {
	select {
	case <-req.granted:
		// 已经关闭过，忽略。
	default:
		close(req.granted)
	}
}

// Release 释放事务 txnID 在 key 上持有的锁，并尝试把锁授予后续等待者。
// 未找到对应请求时为空操作。
func (lm *LockManager) Release(txnID, key string) {
	lm.mu.Lock()
	defer lm.mu.Unlock()

	q := lm.queues[key]
	if q == nil {
		return
	}
	idx := -1
	for i, req := range q.requests {
		if req.txnID == txnID {
			idx = i
			break
		}
	}
	if idx < 0 {
		return
	}
	q.requests = append(q.requests[:idx], q.requests[idx+1:]...)
	if len(q.requests) == 0 {
		delete(lm.queues, key)
		return
	}
	lm.grantLocked(q)
}

// ReleaseAll 释放事务 txnID 在本管理器上持有的全部锁（通常在事务结束时调用）。
func (lm *LockManager) ReleaseAll(txnID string) {
	lm.mu.Lock()
	var affected []*keyQueue
	for key, q := range lm.queues {
		next := q.requests[:0]
		for _, req := range q.requests {
			if req.txnID != txnID {
				next = append(next, req)
			}
		}
		if len(next) == len(q.requests) {
			continue
		}
		q.requests = next
		if len(q.requests) == 0 {
			delete(lm.queues, key)
			continue
		}
		affected = append(affected, q)
	}
	lm.mu.Unlock()

	// 在锁外重新加锁授予，避免持锁重入；受影响队列之间互不影响。
	for _, q := range affected {
		lm.mu.Lock()
		if len(q.requests) > 0 {
			lm.grantLocked(q)
		}
		lm.mu.Unlock()
	}
}

// PendingKeys 返回某事务当前仍在排队（未授予或未释放）的键，主要用于诊断。
func (lm *LockManager) PendingKeys(txnID string) []string {
	lm.mu.Lock()
	defer lm.mu.Unlock()
	var keys []string
	for key, q := range lm.queues {
		for _, req := range q.requests {
			if req.txnID == txnID {
				keys = append(keys, key)
				break
			}
		}
	}
	return keys
}

// waitChannel 返回事务 txnID 在 key 上的授予通知通道；请求不存在时返回 nil。
// 调度器在统一入队完成后通过该通道等待授予，不改变队列顺序。
func (lm *LockManager) waitChannel(txnID, key string) <-chan struct{} {
	lm.mu.Lock()
	defer lm.mu.Unlock()
	q := lm.queues[key]
	if q == nil {
		return nil
	}
	for _, req := range q.requests {
		if req.txnID == txnID {
			return req.granted
		}
	}
	return nil
}
