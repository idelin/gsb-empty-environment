# prefixlb — KV 前缀亲和感知负载均衡

面向大规模多副本大模型推理网关的 Go 负载均衡包，仅依赖标准库。

## 解决的问题

- 纯轮询会破坏各副本已缓存的 KV 前缀，导致重复预填充；
- 纯前缀亲和会让热门前缀把单个副本的显存与排队队列打爆。

`prefixlb` 在 Radix Trie 前缀亲和之上叠加实时负载代价与硬性过载溢流，
同时兼顾命中率与队列均衡。

## 核心组件

- `trie.go`：压缩前缀树（Radix Trie）。每个节点的压缩边是一段连续块哈希，
  节点上的副本集合表示哪些副本缓存了「根 → 该节点」的完整路径。支持：
  - `Insert` 缓存登记（自动边分裂、副本集合沿路径继承）；
  - `LongestMatches` 一次查询返回所有副本的最长匹配前缀块数；
  - `Evict` LRU 驱逐上报，支持压缩边内部分裂与子树级联失效、空链重压缩；
  - 驱逐事件环形缓冲与累计计数，供运维同步审计。
- `ring.go`：带虚拟节点的一致性哈希环（FNV-1a + SplitMix64 混淆），
  用于无前缀命中时的稳定回退，扩缩容只重映射约 `1/(N+1)` 的键。
- `balancer.go`：副本生命周期（注册、健康切换、平滑摘除、缩容清理）、
  实时画像与指标计数。
- `route.go`：路由决策。先求各副本最长前缀匹配，再用可配置代价函数
  （排队请求、在途 Token、剩余显存、前缀命中收益）选最优；任一归一化负载
  分量越过 `OverloadThreshold` 即强制溢流到最低负载副本，并更新其前缀索引。
- `lifecycle.go`：`Acquire/Start/Finish/ReleaseWithoutStart` 等便捷方法，
  直接维护排队与在途计数。

## 代价函数

默认代价（`Config.CostFunc == nil` 时）：

```
cost = QueueWeight*QueueLoad + TokenWeight*TokenLoad
     + MemoryWeight*MemoryLoad - PrefixBonusWeight*MatchRatio
```

所有负载分量归一化到 `[0,1]`，代价越小越优先。传入自定义 `CostFunc`
可完全覆盖默认实现。

## 快速接入

```go
balancer := prefixlb.New(prefixlb.DefaultConfig())
_ = balancer.AddReplica("llm-a", true, 16, 4096)

decision, err := balancer.Route(prefixlb.Request{
    Key:    "conversation-id",
    Blocks: blockHashes, // 系统提示词 + 多轮历史的块哈希链
    Tokens: 320,
})

// 请求完成后登记真实缓存；副本 LRU 驱逐时上报失效路径。
_ = balancer.Finish(decision.ReplicaID, 320, blockHashes)
_, _ = balancer.ReportEviction(decision.ReplicaID, evictedPrefix, time.Now())
```

## 仿真验证

`simulation_*_test.go` 在 8 副本拓扑下回放 Zipf 倾斜热门前缀流量、60 tick
突发过载与 LRU 驱逐事件，并与轮询基线对比。典型结果（固定随机种子）：

- 前缀块命中率约 `0.88`，轮询基线为 `0`；
- 请求级命中率约 `0.80`；
- 突发期触发千次级溢流，P99 最大排队深度保持在队列容量的 1.5 倍以内；
- 各副本承接量最大/最小比约 `1.6`，无单副本垄断。

运行：

```bash
go test ./prefixlb/ -v
go test -race ./prefixlb/
```
