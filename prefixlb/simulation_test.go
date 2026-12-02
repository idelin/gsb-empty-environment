package prefixlb

import (
	"math"
	"math/rand"
	"sort"
	"time"
)

// 仿真拓扑与流量参数。
const (
	simReplicas      = 8
	simQueueCapacity = 12
	simTokenCapacity = 2000
	simMemoryTotal   = 1000
	simBlockCapacity = 64 // 每副本可缓存的块条目上限
	simHotPrefixes   = 12 // 热门会话前缀数量
	simTicks         = 1200
	simBurstStart    = 700
	simBurstEnd      = 760
	simBaseService   = 2 // 每副本每 tick 常规完成请求数
	simBurstService  = 4 // 突发期每副本每 tick 最大完成请求数
)

// simRequest 是仿真中的一个推理请求。
type simRequest struct {
	key       string
	blocks    []BlockHash
	tokens    int64
	arrival   int64
	processed bool
}

// simReplica 模拟副本本地队列与 LRU 块缓存。
type simReplica struct {
	id       string
	queue    []*simRequest
	assigned int64

	// lru 按访问时间从旧到新保存该副本持有的块条目。
	lru []BlockHash
	// paths 保存已缓存的完整路径，key 为会话 key。
	paths map[string][]BlockHash
	// blockOwner 记录每个块哈希当前归属的会话路径，便于级联驱逐。
	blockOwner map[BlockHash]string
}

func newSimReplica(id string) *simReplica {
	return &simReplica{
		id:         id,
		paths:      make(map[string][]BlockHash),
		blockOwner: make(map[BlockHash]string),
	}
}

func (r *simReplica) cachedCount() int { return len(r.lru) }

// cachePath 写入一条完整路径，超出块容量时按 LRU 驱逐最旧路径。
// 返回被驱逐路径的 key（无驱逐返回空串）及其路径块。
func (r *simReplica) cachePath(key string, blocks []BlockHash) (string, []BlockHash) {
	if old, ok := r.paths[key]; ok {
		r.removeBlocks(old)
		delete(r.paths, key)
		for _, block := range old {
			delete(r.blockOwner, block)
		}
	}
	evictedKey := ""
	var evictedBlocks []BlockHash
	for len(r.lru)+len(blocks) > simBlockCapacity {
		oldest := r.lru[0]
		owner := r.blockOwner[oldest]
		evictedBlocks = r.evictPath(owner)
		evictedKey = owner
	}
	r.paths[key] = append([]BlockHash(nil), blocks...)
	for _, block := range blocks {
		r.lru = append(r.lru, block)
		r.blockOwner[block] = key
	}
	return evictedKey, evictedBlocks
}

func (r *simReplica) removeBlocks(blocks []BlockHash) {
	skip := make(map[BlockHash]struct{}, len(blocks))
	for _, block := range blocks {
		skip[block] = struct{}{}
	}
	kept := r.lru[:0]
	for _, block := range r.lru {
		if _, drop := skip[block]; drop {
			continue
		}
		kept = append(kept, block)
	}
	r.lru = kept
}

// evictPath 删除一条路径及其全部块，模拟 LRU 级联失效。
func (r *simReplica) evictPath(key string) []BlockHash {
	blocks, ok := r.paths[key]
	if !ok {
		return nil
	}
	r.removeBlocks(blocks)
	delete(r.paths, key)
	for _, block := range blocks {
		delete(r.blockOwner, block)
	}
	return append([]BlockHash(nil), blocks...)
}

// simReport 汇总一次仿真的统计结果。
type simReport struct {
	routed          int64
	requestHits     int64 // 选中副本命中至少 1 个块的请求
	blockHits       int64 // 命中块总数
	blockDemand     int64 // 请求块总数
	spillovers      int64
	evictionEvents  int64
	queueSamplesMax []int // 每个 tick 的副本最大排队深度
	assignments     map[string]int64
}

func (r *simReport) requestHitRate() float64 {
	if r.routed == 0 {
		return 0
	}
	return float64(r.requestHits) / float64(r.routed)
}

func (r *simReport) blockHitRate() float64 {
	if r.blockDemand == 0 {
		return 0
	}
	return float64(r.blockHits) / float64(r.blockDemand)
}

// p99MaxQueue 返回逐 tick 最大排队深度样本的 P99。
func (r *simReport) p99MaxQueue() int {
	if len(r.queueSamplesMax) == 0 {
		return 0
	}
	sorted := append([]int(nil), r.queueSamplesMax...)
	sort.Ints(sorted)
	idx := (len(sorted) * 99) / 100
	if idx >= len(sorted) {
		idx = len(sorted) - 1
	}
	return sorted[idx]
}

// assignmentCV 返回各副本承接请求数的变异系数，衡量长期均衡度。
func (r *simReport) assignmentCV() float64 {
	if len(r.assignments) == 0 {
		return 0
	}
	var sum float64
	for _, count := range r.assignments {
		sum += float64(count)
	}
	mean := sum / float64(len(r.assignments))
	if mean == 0 {
		return 0
	}
	var variance float64
	for _, count := range r.assignments {
		diff := float64(count) - mean
		variance += diff * diff
	}
	variance /= float64(len(r.assignments))
	return math.Sqrt(variance) / mean
}

// maxMinRatio 返回承接量最大副本与最小副本的比值，衡量倾斜流量下的均衡度。
// 该指标对 Zipf 热点比变异系数更直观且鲁棒。
func (r *simReport) maxMinRatio() float64 {
	if len(r.assignments) == 0 {
		return 1
	}
	minv := int64(math.MaxInt64)
	var maxv int64
	for _, count := range r.assignments {
		if count < minv {
			minv = count
		}
		if count > maxv {
			maxv = count
		}
	}
	if minv == 0 {
		return math.MaxFloat64
	}
	return float64(maxv) / float64(minv)
}

// trafficGenerator 生成带倾斜的多轮会话流量。
type trafficGenerator struct {
	rng       *rand.Rand
	hotChains []*blockChain
	hotTurns  [][]BlockHash
	hotKeys   []string
}

func newTrafficGenerator(seed int64) *trafficGenerator {
	rng := rand.New(rand.NewSource(seed))
	tg := &trafficGenerator{rng: rng}
	for i := 0; i < simHotPrefixes; i++ {
		chain := newBlockChain(100 + i)
		tg.hotChains = append(tg.hotChains, chain)
		tg.hotTurns = append(tg.hotTurns, chain.prefix(8))
		tg.hotKeys = append(tg.hotKeys, "hot-"+itoa(i))
	}
	return tg
}

// arrivalsForTick 按突发阶段返回本 tick 生成的请求数（均值约 6，突发期 5 倍）。
func (tg *trafficGenerator) arrivalsForTick(tick int) int {
	base := 4 + tg.rng.Intn(4)
	if tick >= simBurstStart && tick < simBurstEnd {
		return base * 6
	}
	return base
}

// next 生成一个请求：85% 概率落到热门会话（带长前缀），15% 冷请求。
func (tg *trafficGenerator) next() simRequest {
	if tg.rng.Intn(100) < 85 {
		idx := tg.rng.Intn(simHotPrefixes)
		// Zipf 式倾斜：前 3 个热门前缀占热门流量的 60%。
		if tg.rng.Intn(100) < 60 {
			idx = tg.rng.Intn(3)
		}
		turns := tg.hotTurns[idx]
		extra := 1 + tg.rng.Intn(3)
		blocks := tg.hotChains[idx].prefix(len(turns) + extra)
		return simRequest{
			key:    tg.hotKeys[idx],
			blocks: blocks,
			tokens: int64(80 + tg.rng.Intn(120)),
		}
	}
	chain := newBlockChain(5000 + tg.rng.Intn(1_000_000))
	blocks := chain.prefix(2 + tg.rng.Intn(4))
	return simRequest{
		key:    "cold-" + itoa(tg.rng.Intn(1_000_000)),
		blocks: blocks,
		tokens: int64(60 + tg.rng.Intn(100)),
	}
}

var fixedNow = time.Unix(1_700_000_000, 0)
