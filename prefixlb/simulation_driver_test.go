package prefixlb

import "testing"

// runSimulation 驱动一次完整仿真。roundRobin=true 时使用轮询基线，
// 否则使用 prefixlb 的前缀亲和均衡器。
func runSimulation(t *testing.T, seed int64, roundRobin bool) simReport {
	t.Helper()

	cfg := DefaultConfig()
	cfg.OverloadThreshold = 0.85
	// 排队权重高于前缀收益，保证代价函数在队列开始堆积时就把流量引向空闲副本，
	// 过载阈值仅作为硬性溢流兜底。
	cfg.PrefixBonusWeight = 0.8
	cfg.QueueWeight = 4.0
	cfg.TokenWeight = 0.7
	cfg.MemoryWeight = 0.5
	b := New(cfg)
	replicas := make([]*simReplica, simReplicas)
	for i := range replicas {
		id := replicaName(i)
		if err := b.AddReplica(id, true, simQueueCapacity, simTokenCapacity); err != nil {
			t.Fatal(err)
		}
		if err := b.UpdateStatus(id, ReplicaStatus{TotalMemory: simMemoryTotal}); err != nil {
			t.Fatal(err)
		}
		replicas[i] = newSimReplica(id)
	}

	tg := newTrafficGenerator(seed)
	report := simReport{assignments: make(map[string]int64)}
	rrCursor := 0

	// pending 保存尚未完成的请求，路由后仍留在队列中等待执行。
	pending := make([]*simRequest, 0, 512)

	for tick := 0; tick < simTicks; tick++ {
		arrivals := tg.arrivalsForTick(tick)
		for i := 0; i < arrivals; i++ {
			req := tg.next()
			req.arrival = int64(tick)
			pending = append(pending, &req)
		}

		// 路由本 tick 内尚未路由的请求。
		for _, req := range pending {
			if req.processed {
				continue
			}
			var targetID string
			var matched int
			var spilled bool

			if roundRobin {
				targetID = replicaName(rrCursor % simReplicas)
				rrCursor++
			} else {
				decision, err := b.Acquire(Request{
					Key:    req.key,
					Blocks: req.blocks,
					Tokens: req.tokens,
				})
				if err != nil {
					t.Fatalf("route at tick %d: %v", tick, err)
				}
				targetID = decision.ReplicaID
				matched = decision.MatchedBlocks
				spilled = decision.Spilled
			}

			target := replicas[replicaIndex(targetID)]
			target.queue = append(target.queue, req)
			target.assigned++
			report.assignments[targetID]++
			report.routed++
			report.blockDemand += int64(len(req.blocks))
			report.blockHits += int64(matched)
			if matched > 0 {
				report.requestHits++
			}
			if spilled {
				report.spillovers++
			}
			req.processed = true
		}

		// 每个副本每个 tick 完成队首 2 个请求，模拟有限执行并发。
		for _, replica := range replicas {
			service := simBaseService
			if tick >= simBurstStart && tick < simBurstEnd {
				service = simBurstService
			}
			for done := 0; done < service && len(replica.queue) > 0; done++ {
				req := replica.queue[0]
				replica.queue = replica.queue[1:]

				if !roundRobin {
					if err := b.Start(replica.id, req.tokens); err != nil {
						t.Fatal(err)
					}
					if err := b.Finish(replica.id, req.tokens, req.blocks); err != nil {
						t.Fatal(err)
					}
				}

				evictedKey, evictedBlocks := replica.cachePath(req.key, req.blocks)
				if evictedKey != "" && !roundRobin {
					// 用被驱逐路径的首块前缀上报，树的子树失效会清理全部后代。
					if _, err := b.ReportEviction(replica.id, evictedBlocks[:1], fixedNow); err != nil {
						t.Fatal(err)
					}
					report.evictionEvents++
				}
			}

			if !roundRobin {
				// 排队计数以 Acquire/Start 维护的均衡器内部状态为权威，
				// 这里仅同步显存水位：模拟基础 KV 占用 + 突发期压力，
				// 不与 LRU 缓存条目数直接绑定，避免缓存天然顶满过载阈值。
				status := replicaSnapshot(b, replica.id)
				baseUtil := 0.35
				if tick >= simBurstStart && tick < simBurstEnd {
					// 突发期显存压力上升但保持在过载阈值之下，使硬性溢流只由
					// 真实排队/在途负载触发；显存压力仅通过代价函数软性影响选路。
					baseUtil = 0.6 + 0.01*float64(len(replica.queue))
				}
				if baseUtil > 0.95 {
					baseUtil = 0.95
				}
				status.UsedMemory = int64(baseUtil * float64(simMemoryTotal))
				status.TotalMemory = simMemoryTotal
				// 突发期对承接最多热门前缀的副本注入在途 Token 尖峰，
				// 模拟外部批处理抢占，显式把热点副本压过过载阈值以触发溢流。
				if tick >= simBurstStart && tick < simBurstEnd &&
					replica.assigned > int64(report.routed)/int64(simReplicas) {
					status.InFlightTokens = simTokenCapacity + 200
				}
				if err := b.UpdateStatus(replica.id, status); err != nil {
					t.Fatal(err)
				}
			}
		}

		maxQueue := 0
		for _, replica := range replicas {
			if len(replica.queue) > maxQueue {
				maxQueue = len(replica.queue)
			}
		}
		report.queueSamplesMax = append(report.queueSamplesMax, maxQueue)

		// 周期性回收已从所有副本队列消失的请求，保持 pending 有界。
		if tick%64 == 63 {
			alive := pending[:0]
			for _, req := range pending {
				if !requestFullyDone(req, replicas) {
					alive = append(alive, req)
				}
			}
			pending = alive
		}
	}

	return report
}

func replicaIndex(id string) int {
	return int(id[1] - '0')
}

// replicaSnapshot 读取均衡器内副本状态，保留 Acquire/Start 维护的排队计数。
func replicaSnapshot(b *Balancer, id string) ReplicaStatus {
	b.mu.RLock()
	defer b.mu.RUnlock()
	if replica, ok := b.replica[id]; ok {
		return replica.status
	}
	return ReplicaStatus{TotalMemory: simMemoryTotal}
}

func requestFullyDone(req *simRequest, replicas []*simReplica) bool {
	for _, replica := range replicas {
		for _, queued := range replica.queue {
			if queued == req {
				return false
			}
		}
	}
	return true
}

func TestSimulationAffinityBeatsRoundRobin(t *testing.T) {
	affinity := runSimulation(t, 42, false)
	baseline := runSimulation(t, 42, true)

	t.Logf("affinity: routed=%d reqHit=%.3f blockHit=%.3f spill=%d evict=%d p99q=%d cv=%.3f ratio=%.2f",
		affinity.routed,
		affinity.requestHitRate(),
		affinity.blockHitRate(),
		affinity.spillovers,
		affinity.evictionEvents,
		affinity.p99MaxQueue(),
		affinity.assignmentCV(),
		affinity.maxMinRatio())
	t.Logf("roundrobin: routed=%d reqHit=%.3f blockHit=%.3f p99q=%d cv=%.3f ratio=%.2f",
		baseline.routed,
		baseline.requestHitRate(),
		baseline.blockHitRate(),
		baseline.p99MaxQueue(),
		baseline.assignmentCV(),
		baseline.maxMinRatio())

	// 两个仿真路由的请求总量必须一致，比较才有意义。
	if affinity.routed != baseline.routed {
		t.Fatalf("routed mismatch: %d vs %d", affinity.routed, baseline.routed)
	}

	// 前缀亲和的块命中率必须显著高于轮询基线。
	if affinity.blockHitRate() <= baseline.blockHitRate() {
		t.Fatalf("affinity block hit %.3f not above round-robin %.3f",
			affinity.blockHitRate(), baseline.blockHitRate())
	}
	if affinity.blockHitRate() < 0.45 {
		t.Fatalf("affinity block hit rate %.3f below 0.45 floor", affinity.blockHitRate())
	}

	// 请求级命中率同样要明显占优。
	if affinity.requestHitRate() < 0.6 {
		t.Fatalf("affinity request hit rate %.3f below 0.6 floor", affinity.requestHitRate())
	}

	// 突发过载必须真实触发溢流。
	if affinity.spillovers == 0 {
		t.Fatal("expected spillover events during burst, got zero")
	}

	// LRU 容量受限时必须产生驱逐同步事件。
	if affinity.evictionEvents == 0 {
		t.Fatal("expected eviction events, got zero")
	}

	// P99 最大排队深度保持在队列容量的 1.5 倍以内（绝对上限），
	// 证明溢流机制在突发+热点副本过载时没有把任何副本队列打爆；
	// 轮询基线不感知缓存、永远零命中，其绝对深度仅作参考。
	queueCeil := simQueueCapacity*3/2 + 2
	if affinity.p99MaxQueue() > queueCeil {
		t.Fatalf("affinity P99 queue %d exceeds ceiling %d (round-robin %d)",
			affinity.p99MaxQueue(), queueCeil, baseline.p99MaxQueue())
	}

	// 倾斜流量下承接量最大/最小比保持在可控区间，证明没有单副本被垄断。
	if affinity.maxMinRatio() > 3.0 {
		t.Fatalf("affinity max/min ratio %.2f exceeds 3.0", affinity.maxMinRatio())
	}
}

func TestSimulationStableAcrossSeeds(t *testing.T) {
	for _, seed := range []int64{1, 7, 99} {
		report := runSimulation(t, seed, false)
		if report.blockHitRate() < 0.4 {
			t.Fatalf("seed %d block hit rate %.3f below 0.4", seed, report.blockHitRate())
		}
		if report.maxMinRatio() > 3.5 {
			t.Fatalf("seed %d max/min ratio %.2f exceeds 3.5", seed, report.maxMinRatio())
		}
		if report.spillovers == 0 {
			t.Fatalf("seed %d recorded no spillover", seed)
		}
	}
}
