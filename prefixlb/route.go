package prefixlb

import "sort"

// Route 执行一次前缀亲和感知路由。
//
// 决策顺序：
//  1. 收集健康且未摘除的候选副本，通过 Radix Trie 一次性计算各自最长匹配前缀；
//  2. 若存在前缀命中，按可配置代价函数选择最优副本；最优副本过载则强制溢流
//     到负载最低的非过载副本，并把请求块序列乐观写入该副本前缀索引；
//  3. 若无任何前缀命中，走一致性哈希回退；回退目标过载时同样溢流到最低负载副本；
//  4. 所有候选都过载时，选择全局最低负载副本兜底，保证可用性优先。
func (b *Balancer) Route(req Request) (Decision, error) {
	if len(req.Blocks) == 0 && req.Key == "" {
		return Decision{}, ErrNoAvailableReplica
	}

	b.mu.Lock()
	defer b.mu.Unlock()

	candidates := b.eligibleLocked()
	if len(candidates) == 0 {
		return Decision{}, ErrNoAvailableReplica
	}

	matches := b.trie.LongestMatches(req.Blocks)
	totalBlocks := len(req.Blocks)
	b.routeBlocks = req.Blocks

	anyMatch := false
	for _, replica := range candidates {
		if matches[replica.ID] > 0 {
			anyMatch = true
			break
		}
	}

	var decision Decision
	if anyMatch {
		decision = b.routeByCost(candidates, matches, totalBlocks)
	} else {
		decision = b.routeByRing(candidates, req.Key, totalBlocks)
	}

	if decision.MatchedBlocks > 0 {
		b.metrics.PrefixHits++
	}
	b.metrics.TotalRequests++
	return decision, nil
}

// routeByCost 基于代价函数选择最优副本，处理过载溢流。
func (b *Balancer) routeByCost(candidates []*Replica, matches map[string]int, totalBlocks int) Decision {
	type scored struct {
		replica *Replica
		cost    float64
		matched int
	}

	ranked := make([]scored, 0, len(candidates))
	for _, replica := range candidates {
		matched := matches[replica.ID]
		input := b.costInput(replica, matched, totalBlocks)
		cost := b.evaluate(input)
		ranked = append(ranked, scored{replica: replica, cost: cost, matched: matched})
	}

	// 代价升序，同代价按副本 ID 保证决策确定性。
	sort.Slice(ranked, func(i, j int) bool {
		if ranked[i].cost != ranked[j].cost {
			return ranked[i].cost < ranked[j].cost
		}
		return ranked[i].replica.ID < ranked[j].replica.ID
	})

	best := ranked[0]
	if !b.isOverloaded(best.replica) {
		return Decision{
			ReplicaID:     best.replica.ID,
			MatchedBlocks: best.matched,
			Cost:          best.cost,
			Reason:        ReasonPrefixAffinity,
		}
	}

	// 最优亲和副本已过载：在非过载副本中选择综合负载最低者强制溢流。
	if spill := b.leastLoaded(candidates, false); spill != nil {
		return b.spillTo(spill, matches[spill.ID], totalBlocks)
	}

	// 全部副本过载：可用性优先，仍选全局最低负载副本，并保留溢流语义。
	spill := b.leastLoaded(candidates, true)
	return b.spillTo(spill, matches[spill.ID], totalBlocks)
}

// routeByRing 处理无前缀命中时的一致性哈希回退。
func (b *Balancer) routeByRing(candidates []*Replica, key string, totalBlocks int) Decision {
	targetID := b.ring.Get(key)
	if targetID == "" {
		// 极端兜底：按 ID 字典序选第一个，保证确定性。
		sorted := append([]*Replica(nil), candidates...)
		sort.Slice(sorted, func(i, j int) bool { return sorted[i].ID < sorted[j].ID })
		target := sorted[0]
		if b.isOverloaded(target) {
			if spill := b.leastLoaded(candidates, false); spill != nil {
				return b.spillTo(spill, 0, totalBlocks)
			}
			return b.spillTo(b.leastLoaded(candidates, true), 0, totalBlocks)
		}
		return Decision{ReplicaID: target.ID, Reason: ReasonFallbackAny}
	}

	var target *Replica
	for _, replica := range candidates {
		if replica.ID == targetID {
			target = replica
			break
		}
	}
	if target == nil {
		// 环状态与候选集不一致的防御性兜底（正常不会发生）。
		target = b.leastLoaded(candidates, true)
		return b.spillTo(target, 0, totalBlocks)
	}

	if !b.isOverloaded(target) {
		b.metrics.ConsistentHashing++
		return Decision{ReplicaID: target.ID, Reason: ReasonConsistentHash}
	}

	// 回退目标过载：溢流到最低负载的非过载副本；全过载则全局最低负载兜底。
	if spill := b.leastLoaded(candidates, false); spill != nil {
		return b.spillTo(spill, 0, totalBlocks)
	}
	return b.spillTo(b.leastLoaded(candidates, true), 0, totalBlocks)
}

// spillTo 生成溢流决策，更新溢流计数并同步目标副本前缀索引。
func (b *Balancer) spillTo(replica *Replica, matched int, totalBlocks int) Decision {
	// 乐观写入前缀索引：网关已把请求派发给该副本，其完成后将真实缓存这些块。
	// 若副本因取消等原因未实际缓存，调用方可通过 ReportEviction 做最终对账。
	b.metrics.BlocksSpilled += int64(totalBlocks)
	b.metrics.Spillovers++
	if totalBlocks > 0 {
		b.trie.Insert(replica.ID, b.routeBlocks)
	}
	input := b.costInput(replica, matched, totalBlocks)
	return Decision{
		ReplicaID:     replica.ID,
		MatchedBlocks: matched,
		Cost:          b.evaluate(input),
		Spilled:       true,
		Reason:        ReasonSpillover,
	}
}

// leastLoaded 返回综合负载最低的副本。
// includeOverloaded=false 时只在非过载副本中选择，没有则返回 nil。
func (b *Balancer) leastLoaded(candidates []*Replica, includeOverloaded bool) *Replica {
	var best *Replica
	bestLoad := 0.0
	for _, replica := range candidates {
		if !includeOverloaded && b.isOverloaded(replica) {
			continue
		}
		load := b.loadScore(replica)
		if best == nil || load < bestLoad ||
			(load == bestLoad && replica.ID < best.ID) {
			best = replica
			bestLoad = load
		}
	}
	return best
}

// loadScore 是用于溢流选路的综合负载分（越小越空闲）。
func (b *Balancer) loadScore(replica *Replica) float64 {
	input := b.costInput(replica, 0, 0)
	// 加入按容量归一化的排队原始量微扰，避免多个副本归一化负载完全相同
	// 时退化到字典序，把溢流流量全部堆到同一个副本。
	return b.cfg.QueueWeight*input.QueueLoad +
		float64(input.QueuedRequests)/
			(float64(replica.queueCapacity)*1000.0) +
		b.cfg.TokenWeight*input.TokenLoad +
		b.cfg.MemoryWeight*input.MemoryLoad
}

func (b *Balancer) costInput(replica *Replica, matched, totalBlocks int) CostInput {
	status := replica.status
	return CostInput{
		ReplicaID:       replica.ID,
		MatchedBlocks:   matched,
		TotalBlocks:     totalBlocks,
		QueuedRequests:  status.QueuedRequests,
		InFlightTokens:  status.InFlightTokens,
		FreeMemoryRatio: status.freeMemoryRatio(),
		QueueLoad: clamp01(float64(status.QueuedRequests) /
			float64(replica.queueCapacity)),
		TokenLoad: clamp01(float64(status.InFlightTokens) /
			float64(replica.tokenCapacity)),
		MemoryLoad: status.memoryUtil(),
	}
}

func (b *Balancer) evaluate(input CostInput) float64 {
	if b.cfg.CostFunc != nil {
		return b.cfg.CostFunc(input)
	}
	return defaultCost(b.cfg, input)
}
