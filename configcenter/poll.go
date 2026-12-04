package configcenter

import (
	"context"
	"sync"
	"time"
)

// DefaultPollTimeout 是客户端未显式指定超时时的长轮询挂起时长。
const DefaultPollTimeout = 30 * time.Second

// pollHub 维护所有挂起的长轮询等待者。扇出时对每个等待者独立做
// 最终合成视图差量判定，只向视图确实变化的等待者发送信号，
// 从而避免灰度发布对未命中实例的无效唤醒（防惊群）。
type pollHub struct {
	mu       sync.Mutex
	nextID   uint64
	watchers map[uint64]*watcher
}

type watcher struct {
	id     uint64
	inst   Instance
	vector map[string]string
	ch     chan struct{} // 缓冲 1：多次变更合并为一次唤醒
}

func newPollHub() *pollHub {
	return &pollHub{watchers: make(map[uint64]*watcher)}
}

func (h *pollHub) add(w *watcher) {
	h.mu.Lock()
	h.nextID++
	w.id = h.nextID
	h.watchers[w.id] = w
	h.mu.Unlock()
}

func (h *pollHub) remove(id uint64) {
	h.mu.Lock()
	delete(h.watchers, id)
	h.mu.Unlock()
}

func (h *pollHub) count() int {
	h.mu.Lock()
	defer h.mu.Unlock()
	return len(h.watchers)
}

// broadcast 在一次状态提交后执行精准扇出：拷贝等待者快照后逐个判定，
// 判定本身不加 hub 锁，避免与状态锁产生嵌套。
func (h *pollHub) broadcast(c *Center) {
	h.mu.Lock()
	watchers := make([]*watcher, 0, len(h.watchers))
	for _, w := range h.watchers {
		watchers = append(watchers, w)
	}
	h.mu.Unlock()

	for _, w := range watchers {
		if len(c.ComputeChanges(w.inst, w.vector)) == 0 {
			continue
		}
		select {
		case w.ch <- struct{}{}:
		default: // 已有待处理信号，变更已被合并
		}
	}
}

// VectorFromViews 从 ResolveAll 结果提取客户端应持有的
// namespace -> 有效 ReleaseID 向量。
func VectorFromViews(views map[string]*View) map[string]string {
	vector := make(map[string]string, len(views))
	for namespace, view := range views {
		if view != nil {
			vector[namespace] = view.ReleaseID
		}
	}
	return vector
}

// ComputeChanges 针对客户端向量，重算实例在每个命名空间上的最终合成
// 视图，并按“有效 ReleaseID 变化 或 内容哈希变化”判定差量。
// 返回发生变化的命名空间及其最新视图、相对旧版本的增量操作。
func (c *Center) ComputeChanges(in Instance, vector map[string]string) map[string]Change {
	in = c.normalize(in)
	c.mu.RLock()
	defer c.mu.RUnlock()

	changes := make(map[string]Change)
	for namespace, token := range vector {
		st := c.namespaces[namespace]
		if st == nil || st.current == nil {
			continue
		}
		current := c.resolveLocked(st, in, namespace)
		changed := current.ReleaseID != token

		// 内容哈希兜底：即便令牌形式未变，只要可重放的旧视图哈希
		// 与当前合成哈希不同，也必须唤醒。
		if !changed {
			if oldEntries, oldHash, ok := c.replayTokenLocked(st, in, token); ok && oldHash != current.Hash {
				changed = true
				_ = oldEntries
			}
		}
		if !changed {
			continue
		}

		change := Change{
			ReleaseID: current.ReleaseID,
			Hash:      current.Hash,
			Entries:   cloneStringMap(current.Entries),
		}
		if oldEntries, _, ok := c.replayTokenLocked(st, in, token); ok {
			change.Delta = DiffEntries(oldEntries, current.Entries)
		}
		changes[namespace] = change
	}
	return changes
}

// replayTokenLocked 依据客户端报告的有效令牌，从不可变 Release 与
// 分支修订历史重放其当时持有的合成视图，用于哈希比对与差量计算。
// 调用方持 c.mu 读锁。
func (c *Center) replayTokenLocked(st *namespaceState, in Instance, token string) (map[string]string, string, bool) {
	trunkID, branchID, revision, ok := ParseEffectiveToken(token)
	if !ok {
		return nil, "", false
	}
	rel := st.byID[trunkID]
	if rel == nil {
		return nil, "", false
	}
	entries := mergeTrunkLocked(rel, in.Cluster)

	if branchID != "" {
		branch := c.branches[branchID]
		if branch == nil {
			return nil, "", false
		}
		var delta map[string]Entry
		for _, rev := range branch.Revisions {
			if rev.Revision == revision {
				delta = rev.Namespaces[st.name]
				break
			}
		}
		if delta == nil && branch.Revision == revision {
			delta = branch.Namespaces[st.name]
		}
		if delta != nil && len(delta) > 0 {
			applyEntryOverlay(entries, delta)
		}
	}
	return entries, ContentHash(entries), true
}

// Poll 发起一次长轮询：
//  1. 先用当前状态做即时差量检查（客户端向量过期时立即返回）；
//  2. 否则挂起，由状态提交后的精准扇出唤醒；
//  3. 到达 timeout 仍无变化则返回 TimedOut；ctx 取消则返回 ctx.Err。
//
// 被唤醒后会重新计算最新差量，因此多次快速变更会被合并为一次响应。
func (c *Center) Poll(ctx context.Context, req PollRequest) (*PollResponse, error) {
	if ctx == nil {
		ctx = context.Background()
	}
	timeout := req.Timeout
	if timeout <= 0 {
		timeout = DefaultPollTimeout
	}
	in := c.normalize(req.Instance)
	vector := cloneStringMap(req.Vector)

	w := &watcher{
		inst:   in,
		vector: vector,
		ch:     make(chan struct{}, 1),
	}
	c.hub.add(w)
	defer c.hub.remove(w.id)

	deadline := time.Now().Add(timeout)
	for {
		if changes := c.ComputeChanges(in, vector); len(changes) > 0 {
			return &PollResponse{Changes: changes}, nil
		}
		remaining := time.Until(deadline)
		if remaining <= 0 {
			return &PollResponse{TimedOut: true}, nil
		}
		timer := time.NewTimer(remaining)
		select {
		case <-w.ch:
			timer.Stop()
		case <-timer.C:
			// 定时器与唤醒信号可能同时就绪（高负载调度延迟）；
			// 超时前做最终复核，确有变化则返回差量而非误报超时。
			if changes := c.ComputeChanges(in, vector); len(changes) > 0 {
				return &PollResponse{Changes: changes}, nil
			}
			return &PollResponse{TimedOut: true}, nil
		case <-ctx.Done():
			timer.Stop()
			return nil, ctx.Err()
		}
	}
}
