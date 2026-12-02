package prefixlb

// Acquire 执行路由并立即把请求计入目标副本排队队列（QueuedRequests+1）。
// 适用于网关路由后请求先进入副本队列的场景。
func (b *Balancer) Acquire(req Request) (Decision, error) {
	decision, err := b.Route(req)
	if err != nil {
		return Decision{}, err
	}
	b.mu.Lock()
	if replica, ok := b.replica[decision.ReplicaID]; ok {
		replica.status.QueuedRequests++
	}
	b.mu.Unlock()
	return decision, nil
}

// Start 把请求从排队队列移入执行态：QueuedRequests-1，InFlightTokens 增加。
func (b *Balancer) Start(replicaID string, tokens int64) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	replica, ok := b.replica[replicaID]
	if !ok {
		return ErrUnknownReplica(replicaID)
	}
	if replica.status.QueuedRequests > 0 {
		replica.status.QueuedRequests--
	}
	replica.status.InFlightTokens += tokens
	return nil
}

// Finish 标记请求执行完成：扣减在途 Token，并登记该副本已缓存的块序列。
// blocks 传 nil 表示不更新前缀索引。
func (b *Balancer) Finish(replicaID string, tokens int64, blocks []BlockHash) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	replica, ok := b.replica[replicaID]
	if !ok {
		return ErrUnknownReplica(replicaID)
	}
	replica.status.InFlightTokens -= tokens
	if replica.status.InFlightTokens < 0 {
		replica.status.InFlightTokens = 0
	}
	if len(blocks) > 0 {
		b.trie.Insert(replicaID, blocks)
	}
	return nil
}

// ReleaseWithoutStart 用于请求入队后被取消/重试、从未开始执行的场景，
// 仅回滚排队计数。
func (b *Balancer) ReleaseWithoutStart(replicaID string) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	replica, ok := b.replica[replicaID]
	if !ok {
		return ErrUnknownReplica(replicaID)
	}
	if replica.status.QueuedRequests > 0 {
		replica.status.QueuedRequests--
	}
	return nil
}

// AdjustMemory 按增量更新副本已用显存（正数表示占用增加）。
func (b *Balancer) AdjustMemory(replicaID string, delta int64) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	replica, ok := b.replica[replicaID]
	if !ok {
		return ErrUnknownReplica(replicaID)
	}
	replica.status.UsedMemory += delta
	if replica.status.UsedMemory < 0 {
		replica.status.UsedMemory = 0
	}
	return nil
}

// ErrUnknownReplica 构造未知副本错误，便于生命周期方法复用。
func ErrUnknownReplica(id string) error {
	return &unknownReplicaError{id: id}
}

type unknownReplicaError struct{ id string }

func (e *unknownReplicaError) Error() string {
	return "prefixlb: unknown replica: " + e.id
}
