package prefixlb

import (
	"errors"
	"math"
	"sort"
	"sync"
	"time"
)

// 路由决策原因。
const (
	ReasonPrefixAffinity = "prefix_affinity" // 代价函数选出的前缀亲和副本
	ReasonSpillover      = "spillover"       // 亲和副本过载，强制溢流到低负载副本
	ReasonConsistentHash = "consistent_hash" // 无前缀命中，一致性哈希回退
	ReasonFallbackAny    = "fallback_any"    // 回退环不可用时的确定性兜底
)

// ErrNoAvailableReplica 表示当前没有健康且未摘除的副本可承接请求。
var ErrNoAvailableReplica = errors.New("prefixlb: no available replica")

// Request 描述一次待路由的推理请求。
type Request struct {
	// Key 是会话/请求维度的一致性键（如 conversation id），用于回退哈希。
	Key string
	// Blocks 是按顺序计算出的 Token 块哈希序列（系统提示词 + 多轮历史）。
	Blocks []BlockHash
	// Tokens 是本请求在途 Token 数（预填充 + 解码估算）。
	Tokens int64
}

// ReplicaStatus 是副本实时运行画像，由副本心跳/指标上报驱动。
type ReplicaStatus struct {
	// QueuedRequests 是副本当前排队请求数。
	QueuedRequests int64
	// InFlightTokens 是副本在途 Token 负载（预填充与解码中的 Token 总和）。
	InFlightTokens int64
	// UsedMemory 与 TotalMemory 是显存水位（单位由调用方约定，如字节）。
	UsedMemory  int64
	TotalMemory int64
}

// memoryUtil 返回已用显存比例 [0,1]；总量非法时返回 1（视为最危险）。
func (s ReplicaStatus) memoryUtil() float64 {
	if s.TotalMemory <= 0 {
		return 1
	}
	util := float64(s.UsedMemory) / float64(s.TotalMemory)
	if util < 0 {
		return 0
	}
	if util > 1 {
		return 1
	}
	return util
}

// freeMemoryRatio 返回剩余显存比例 [0,1]。
func (s ReplicaStatus) freeMemoryRatio() float64 {
	return 1 - s.memoryUtil()
}

// Replica 是均衡器维护的副本运行态。
type Replica struct {
	ID string
	// Healthy=false 的副本不参与候选，但保留缓存索引，恢复后无需冷启动。
	Healthy bool
	// Draining 表示平滑摘除中：不再接收新请求，但在途请求可正常完成。
	Draining bool

	status ReplicaStatus
	// 队列容量/在途 Token 的归一化基准，用于跨副本可比的负载评估。
	queueCapacity int64
	tokenCapacity int64
}

// Snapshot 返回副本状态的只读快照。
func (r *Replica) Snapshot() ReplicaStatus {
	return r.status
}

// CostInput 是代价函数的输入快照，同时提供原始值与归一化值。
type CostInput struct {
	ReplicaID string
	// MatchedBlocks 是该副本对当前请求的最长匹配前缀块数。
	MatchedBlocks int
	// TotalBlocks 是当前请求的总块数。
	TotalBlocks int

	QueuedRequests  int64
	InFlightTokens  int64
	FreeMemoryRatio float64

	// 归一化负载分量，均落在 [0,1] 区间（基于副本上报的容量基准）。
	QueueLoad  float64
	TokenLoad  float64
	MemoryLoad float64
}

// MatchRatio 返回前缀块命中率 [0,1]。
func (c CostInput) MatchRatio() float64 {
	if c.TotalBlocks <= 0 {
		return 0
	}
	return float64(c.MatchedBlocks) / float64(c.TotalBlocks)
}

// CostFunc 由调用方自定义；返回值越小越优先。
type CostFunc func(CostInput) float64

// Config 控制均衡器行为，建议通过 DefaultConfig 初始化后再修改。
type Config struct {
	// 代价函数各分量权重（CostFunc 为 nil 时生效）。
	PrefixBonusWeight float64 // 前缀命中率收益（越大越亲和）
	QueueWeight       float64 // 排队请求代价
	TokenWeight       float64 // 在途 Token 代价
	MemoryWeight      float64 // 显存占用代价

	// 过载阈值：任一归一化负载分量超过该值即判定过载，触发强制溢流。
	OverloadThreshold float64

	// 一致性哈希环每个副本的虚拟节点数。
	VirtualNodes int
	// 驱逐同步事件环形缓冲容量。
	EvictionRingSize int

	// CostFunc 非空时完全覆盖默认代价函数。
	CostFunc CostFunc
}

// DefaultConfig 返回可直接使用的默认配置。
func DefaultConfig() Config {
	return Config{
		PrefixBonusWeight: 2.0,
		QueueWeight:       1.0,
		TokenWeight:       0.7,
		MemoryWeight:      0.5,
		OverloadThreshold: 0.85,
		VirtualNodes:      64,
		EvictionRingSize:  256,
	}
}

func (c *Config) normalize() {
	if c.PrefixBonusWeight == 0 && c.QueueWeight == 0 &&
		c.TokenWeight == 0 && c.MemoryWeight == 0 && c.CostFunc == nil {
		defaults := DefaultConfig()
		c.PrefixBonusWeight = defaults.PrefixBonusWeight
		c.QueueWeight = defaults.QueueWeight
		c.TokenWeight = defaults.TokenWeight
		c.MemoryWeight = defaults.MemoryWeight
	}
	if c.OverloadThreshold <= 0 || c.OverloadThreshold > 1 {
		c.OverloadThreshold = DefaultConfig().OverloadThreshold
	}
	if c.VirtualNodes <= 0 {
		c.VirtualNodes = DefaultConfig().VirtualNodes
	}
	if c.EvictionRingSize <= 0 {
		c.EvictionRingSize = DefaultConfig().EvictionRingSize
	}
}

// defaultCost 是默认加权代价：负载项之和减去前缀命中收益。
func defaultCost(weights Config, in CostInput) float64 {
	return weights.QueueWeight*in.QueueLoad +
		weights.TokenWeight*in.TokenLoad +
		weights.MemoryWeight*in.MemoryLoad -
		weights.PrefixBonusWeight*in.MatchRatio()
}

// Decision 是一次路由决策结果。
type Decision struct {
	ReplicaID     string
	MatchedBlocks int
	Cost          float64
	Spilled       bool
	Reason        string
}

// Metrics 汇总均衡器计数器。
type Metrics struct {
	TotalRequests     int64
	PrefixHits        int64 // 最终选中副本至少命中 1 个块的请求数
	Spillovers        int64
	ConsistentHashing int64
	EvictionsReported int64
	BlocksSpilled     int64 // 溢流时乐观写入前缀索引的块数
}

// Balancer 是前缀亲和感知负载均衡器，并发安全。
type Balancer struct {
	mu      sync.RWMutex
	cfg     Config
	trie    *prefixTrie
	ring    *hashRing
	replica map[string]*Replica
	// ringOrder 是当前一致性哈希环上的副本 ID（健康且未摘除），有序。
	ringOrder []string
	metrics   Metrics
	// routeBlocks 是当前 Route 调用的块序列，溢流时用于更新目标副本前缀索引。
	routeBlocks []BlockHash
}

// New 创建均衡器。
func New(cfg Config) *Balancer {
	cfg.normalize()
	return &Balancer{
		cfg:     cfg,
		trie:    newPrefixTrie(cfg.EvictionRingSize),
		ring:    newHashRing(cfg.VirtualNodes),
		replica: make(map[string]*Replica),
	}
}

// Config 返回均衡器配置的副本。
func (b *Balancer) Config() Config {
	b.mu.RLock()
	defer b.mu.RUnlock()
	return b.cfg
}

// AddReplica 注册新副本（扩容）。queueCapacity/tokenCapacity 为归一化基准，
// 非正时回退为 1，避免除零。
func (b *Balancer) AddReplica(id string, healthy bool, queueCapacity, tokenCapacity int64) error {
	if id == "" {
		return errors.New("prefixlb: replica id must not be empty")
	}
	b.mu.Lock()
	defer b.mu.Unlock()
	if _, exists := b.replica[id]; exists {
		return errors.New("prefixlb: replica already exists: " + id)
	}
	if queueCapacity <= 0 {
		queueCapacity = 1
	}
	if tokenCapacity <= 0 {
		tokenCapacity = 1
	}
	b.replica[id] = &Replica{
		ID:            id,
		Healthy:       healthy,
		queueCapacity: queueCapacity,
		tokenCapacity: tokenCapacity,
	}
	b.rebuildRingLocked()
	return nil
}

// SetHealth 更新副本健康状态；不健康副本退出候选与回退环但保留缓存索引。
func (b *Balancer) SetHealth(id string, healthy bool) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	replica, ok := b.replica[id]
	if !ok {
		return errors.New("prefixlb: unknown replica: " + id)
	}
	if replica.Healthy != healthy {
		replica.Healthy = healthy
		b.rebuildRingLocked()
	}
	return nil
}

// BeginDrain 进入平滑摘除：停止接收新请求，在途请求由调用方继续走完。
func (b *Balancer) BeginDrain(id string) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	replica, ok := b.replica[id]
	if !ok {
		return errors.New("prefixlb: unknown replica: " + id)
	}
	if !replica.Draining {
		replica.Draining = true
		b.rebuildRingLocked()
	}
	return nil
}

// EndDrain 结束平滑摘除，副本重新可路由。
func (b *Balancer) EndDrain(id string) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	replica, ok := b.replica[id]
	if !ok {
		return errors.New("prefixlb: unknown replica: " + id)
	}
	if replica.Draining {
		replica.Draining = false
		b.rebuildRingLocked()
	}
	return nil
}

// RemoveReplica 彻底删除副本（缩容），同时清理其全部前缀索引。
func (b *Balancer) RemoveReplica(id string) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	if _, ok := b.replica[id]; !ok {
		return errors.New("prefixlb: unknown replica: " + id)
	}
	delete(b.replica, id)
	b.trie.RemoveReplica(id)
	b.rebuildRingLocked()
	return nil
}

// UpdateStatus 上报副本实时排队/在途/显存画像。
func (b *Balancer) UpdateStatus(id string, status ReplicaStatus) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	replica, ok := b.replica[id]
	if !ok {
		return errors.New("prefixlb: unknown replica: " + id)
	}
	replica.status = status
	return nil
}

// ReportCache 上报副本新缓存的块序列（通常是请求完成后的真实缓存确认）。
func (b *Balancer) ReportCache(id string, blocks []BlockHash) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	if _, ok := b.replica[id]; !ok {
		return errors.New("prefixlb: unknown replica: " + id)
	}
	b.trie.Insert(id, blocks)
	return nil
}

// ReportEviction 上报副本 LRU 驱逐：path 及其后代路径在该副本上失效。
func (b *Balancer) ReportEviction(id string, path []BlockHash, at time.Time) (int, error) {
	b.mu.Lock()
	defer b.mu.Unlock()
	if _, ok := b.replica[id]; !ok {
		return 0, errors.New("prefixlb: unknown replica: " + id)
	}
	removed := b.trie.Evict(id, path)
	if at.IsZero() {
		at = time.Now()
	}
	b.trie.recordEvent(EvictionEvent{
		ReplicaID:    id,
		PathLen:      len(path),
		RemovedCount: removed,
		At:           at,
	})
	b.metrics.EvictionsReported++
	return removed, nil
}

// EvictionEvents 返回驱逐同步事件（按时间先后）。
func (b *Balancer) EvictionEvents() []EvictionEvent {
	return b.trie.EvictionEvents()
}

// rebuildRingLocked 用当前健康且未摘除的副本集合重建一致性哈希环。
func (b *Balancer) rebuildRingLocked() {
	ids := make([]string, 0, len(b.replica))
	for id, replica := range b.replica {
		if replica.Healthy && !replica.Draining {
			ids = append(ids, id)
		}
	}
	sort.Strings(ids)
	b.ringOrder = ids
	b.ring.rebuild(ids)
}

// eligibleLocked 收集当前可承接新请求的副本。
func (b *Balancer) eligibleLocked() []*Replica {
	out := make([]*Replica, 0, len(b.replica))
	for _, replica := range b.replica {
		if replica.Healthy && !replica.Draining {
			out = append(out, replica)
		}
	}
	return out
}

// isOverloaded 判断副本任一归一化负载分量是否越过过载阈值。
func (b *Balancer) isOverloaded(replica *Replica) bool {
	queueLoad := clamp01(float64(replica.status.QueuedRequests) /
		float64(replica.queueCapacity))
	tokenLoad := clamp01(float64(replica.status.InFlightTokens) /
		float64(replica.tokenCapacity))
	memoryLoad := replica.status.memoryUtil()
	return queueLoad > b.cfg.OverloadThreshold ||
		tokenLoad > b.cfg.OverloadThreshold ||
		memoryLoad > b.cfg.OverloadThreshold
}

func clamp01(v float64) float64 {
	if math.IsNaN(v) || v < 0 {
		return 0
	}
	if v > 1 {
		return 1
	}
	return v
}

// Metrics 返回计数器快照。
func (b *Balancer) Metrics() Metrics {
	b.mu.RLock()
	defer b.mu.RUnlock()
	return b.metrics
}

// CachedBlockCount 返回副本当前登记的缓存块条目数。
func (b *Balancer) CachedBlockCount(id string) int {
	b.mu.RLock()
	defer b.mu.RUnlock()
	return b.trie.ReplicaBlockCount(id)
}

// AvailableReplicas 返回当前可路由副本 ID 的有序快照。
func (b *Balancer) AvailableReplicas() []string {
	b.mu.RLock()
	defer b.mu.RUnlock()
	out := make([]string, len(b.ringOrder))
	copy(out, b.ringOrder)
	return out
}
