package mvcc

import (
	"sort"
	"sync"
	"time"
)

// Lease 是一个带 TTL 的租约；TTL 到期时引擎原子删除其绑定的全部键。
type Lease struct {
	ID  int64
	TTL int64
	// Deadline 是纳秒时间戳（time.Now().UnixNano 基准）。
	deadline int64

	mu   sync.Mutex
	keys map[string]struct{}
}

// Remaining 返回剩余存活秒数（向下取整，不小于 0）。
func (l *Lease) Remaining() int64 {
	left := l.deadline - time.Now().UnixNano()
	if left <= 0 {
		return 0
	}
	return (left + int64(time.Second) - 1) / int64(time.Second)
}

// Keys 返回当前绑定键的快照副本。
func (l *Lease) Keys() [][]byte {
	l.mu.Lock()
	defer l.mu.Unlock()
	out := make([][]byte, 0, len(l.keys))
	for k := range l.keys {
		out = append(out, []byte(k))
	}
	sort.Slice(out, func(i, j int) bool { return string(out[i]) < string(out[j]) })
	return out
}

// leaseManager 管理全部租约。
type leaseManager struct {
	mu     sync.Mutex
	leases map[int64]*Lease
	engine *Engine
}

func newLeaseManager(e *Engine) *leaseManager {
	return &leaseManager{leases: make(map[int64]*Lease), engine: e}
}

// Grant 创建一个 ttlSeconds 后到期的租约。
func (lm *leaseManager) grant(ttlSeconds int64) *Lease {
	id := lm.engine.leaseSeq.Add(1)
	lease := &Lease{
		ID:       id,
		TTL:      ttlSeconds,
		deadline: time.Now().Add(time.Duration(ttlSeconds) * time.Second).UnixNano(),
		keys:     make(map[string]struct{}),
	}
	lm.mu.Lock()
	lm.leases[id] = lease
	lm.mu.Unlock()
	return lease
}

func (lm *leaseManager) exists(id int64) bool {
	lm.mu.Lock()
	_, ok := lm.leases[id]
	lm.mu.Unlock()
	return ok
}

func (lm *leaseManager) attach(id int64, key []byte) {
	lm.mu.Lock()
	lease, ok := lm.leases[id]
	lm.mu.Unlock()
	if !ok {
		return
	}
	lease.mu.Lock()
	lease.keys[string(key)] = struct{}{}
	lease.mu.Unlock()
}

func (lm *leaseManager) detach(id int64, key []byte) {
	lm.mu.Lock()
	lease, ok := lm.leases[id]
	lm.mu.Unlock()
	if !ok {
		return
	}
	lease.mu.Lock()
	delete(lease.keys, string(key))
	lease.mu.Unlock()
}

// revoke 在引擎写事务内删除租约绑定的全部键并回收租约。
// 调用方必须持有 Engine.mu。
func (lm *leaseManager) revokeLocked(id int64) ([]*Event, bool) {
	lm.mu.Lock()
	lease, ok := lm.leases[id]
	if !ok {
		lm.mu.Unlock()
		return nil, false
	}
	delete(lm.leases, id)
	keys := lease.Keys()
	lm.mu.Unlock()

	var events []*Event
	for _, key := range keys {
		if ev, ok := lm.engine.internalDelete(key); ok {
			events = append(events, ev)
		}
	}
	return events, true
}

// expireDue 扫描并原子级联删除所有已到期租约，返回发布的删除事件。
func (lm *leaseManager) expireDue(nowNs int64) []*Event {
	lm.mu.Lock()
	var due []int64
	for id, lease := range lm.leases {
		if lease.deadline <= nowNs {
			due = append(due, id)
		}
	}
	lm.mu.Unlock()
	if len(due) == 0 {
		return nil
	}
	sort.Slice(due, func(i, j int) bool { return due[i] < due[j] })

	lm.engine.mu.Lock()
	var events []*Event
	for _, id := range due {
		lm.engine.beginBatch()
		evs, ok := lm.revokeLocked(id)
		if ok {
			events = append(events, evs...)
			lm.engine.commit(evs)
		} else {
			lm.engine.rollbackBatch()
		}
	}
	lm.engine.mu.Unlock()
	return events
}

func (e *Engine) leaseLoop(wg *sync.WaitGroup) {
	defer wg.Done()
	ticker := time.NewTicker(e.leaseTick)
	defer ticker.Stop()
	for {
		select {
		case <-e.stopCh:
			return
		case now := <-ticker.C:
			e.leases.expireDue(now.UnixNano())
		}
	}
}

// GrantLease 创建一个 TTL 为 ttlSeconds 的租约。
func (e *Engine) GrantLease(ttlSeconds int64) (*Lease, error) {
	if ttlSeconds <= 0 {
		return nil, ErrInvalidTTL
	}
	return e.leases.grant(ttlSeconds), nil
}

// RevokeLease 立即回收租约并原子删除其绑定的全部键，DELETE 事件会推给 Watcher。
func (e *Engine) RevokeLease(id int64) (int64, error) {
	e.mu.Lock()
	e.beginBatch()
	events, ok := e.leases.revokeLocked(id)
	if !ok {
		e.rollbackBatch()
		e.mu.Unlock()
		return 0, ErrLeaseNotFound
	}
	deleted := int64(len(events))
	e.commit(events)
	e.mu.Unlock()
	return deleted, nil
}

// KeepAlive 续租，把到期时间向后延长一个 TTL；租约不存在时返回错误。
func (e *Engine) KeepAlive(id int64) (*Lease, error) {
	e.leases.mu.Lock()
	lease, ok := e.leases.leases[id]
	e.leases.mu.Unlock()
	if !ok {
		return nil, ErrLeaseNotFound
	}
	lease.mu.Lock()
	lease.deadline = time.Now().Add(time.Duration(lease.TTL) * time.Second).UnixNano()
	lease.mu.Unlock()
	return lease, nil
}
