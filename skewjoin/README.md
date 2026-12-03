# skewjoin：倾斜感知连接计划拆分与路由执行包

仅依赖 Go 标准库、泛型实现的分布式等值连接 Skew-Aware 规划/路由/并发执行包。
模块路径 `prescreen.local/ps-d2b91acd2b/skewjoin`，Go 1.22+。

## 解决的问题

多 Worker 按 `hash(key) mod W` 重分布做等值连接时，占比超过 30% 的热点键
（如 `user_id = 0` 或 NULL 占位键）会把该键的全部行压到同一个 Worker，
造成 OOM 或百倍拖慢。本包实现 **Split-and-Broadcast 混合拆分连接**：

- 热点键（`HeavyKeys`）的**左表行按键轮询拆分**到全部 Worker，每行恰好落一个目标；
- 热点键的**右表行广播**到持有该键左行的全部 Worker，每个持有方恰好收到完整右集合一次；
- 非热点键左右双边仍按同一 `hash(key) mod W` 精确同哈希匹配；
- 优化器对「常规全哈希 / Split-and-Broadcast / 全量广播」三种计划给出
  行级台账级精确的网络字节与内存代价，并按约束与加权评分自动选路。

## 包内文件

| 文件 | 职责 |
| --- | --- |
| `row.go` | `Row`/`Match`/`Pair`、`Env`（哈希与精确线长计量）、FNV 默认哈希、结果对拍工具 |
| `heavy.go` | 精确直方图、两阶段采样直方图检测器、运行期分区统计、30% 严格阈值识别 |
| `cost.go` | 三种策略的 `Cost`（网络字节/每 Worker 入站/峰值内存/行数/不均衡度）与 `SelectStrategy` |
| `plan.go` | `Planner`、`Plan`、`Distribution`（WorkerBundle + Delivery 台账 + KeyRoute）、算子计划 `OperatorPlan` |
| `execute.go` | `Cluster` 并发 Worker（每 Worker 一个 goroutine 本地哈希连接）、`ReferenceJoin` 单机参考、统计 |
| `skewjoin_test.go` | 全部对拍/不变量/负载均衡/随机化测试 |
| `example_test.go` | 端到端可运行示例 |

## 核心 API

```go
env := &skewjoin.Env[UserKey, Order, Account]{
    Hash:      skewjoin.DefaultHash[UserKey],
    KeyBytes:  func(k UserKey) int { return 16 },
    LeftBytes: func(o Order) int { return 16 + len(o.Region) },
    RightBytes: func(a Account) int { return 16 + len(a.Name) },
}

planner, _ := skewjoin.NewPlanner(skewjoin.Config[UserKey, Order, Account]{
    Workers:   8,
    Env:       env,
    Threshold: 0.30,                 // 严格 > 30% 判重
    Detection: skewjoin.DetectTwoPhaseSampling, // 或 DetectExactHistogram / DetectPartitionStats
    Sample:    skewjoin.SampleOptions{Ratio: 0.1, Seed: 7},
})

plan, _ := planner.Plan(leftRows, rightRows) // 自动识别 HeavyKeys 并选路
fmt.Println(plan.HeavyKeys, plan.Strategy, plan.Reason)

result, _ := skewjoin.NewCluster(env).Execute(context.Background(), plan.Distribution)
reference := skewjoin.ReferenceJoin(leftRows, rightRows)
skewjoin.PairMultisetEqual(result.Matches, reference) // 按 (Left.ID, Right.ID) 多重集零误差比对
```

也可用 `planner.Route(left, right, skewjoin.StrategyFullHash)` 等强制生成任一策略的
`Distribution`（三种策略均保证结果正确，测试对三者全部对拍）。

## 精确代价模型

代价直接由路由台账逐行累加，因此模型值与实际分发完全一致（测试用
`reflect.DeepEqual` 校验 `Route(...).Cost == Plan.Costs[s]`，并对账
`sum(Delivery.Bytes) == Cost.NetworkBytes`）：

- `NetworkBytes`：所有投递的线字节总和，广播按副本数重复计费；
- `WorkerCosts[w].NetworkBytes`：Worker w 的入站字节；
- `MaxWorkerMemoryBytes`：`左字节 + 右字节 + 右行数 * HashEntryOverhead(默认64)`；
- `MaxWorkerRows` / `MaxRowImbalance = maxRows/avgRows - 1`：OOM 与均衡维度；
- `BroadcastCopies`：广播副本投递总数。

选路规则：`Force` 优先；否则应用 `MemoryLimitBytes` 硬约束与可选
`MaxByteImbalance` 均衡守卫；在可行候选中取
`Score = NetworkWeight*NetworkBytes + MemoryWeight*MaxWorkerMemoryBytes`
最小者，平局按 FullHash → SplitBroadcast → FullBroadcast 顺序。

## 不变量保证（测试逐行校验）

- 每条左表行在所有 Worker 束中恰好出现一次，且归属符合路由规则；
- 非倾斜键左右行均落在 `hash(key) mod W` 同一 Worker；
- 倾斜左行按键轮询，每 Worker 计数差 ≤ 1；
- 每个倾斜右行只投递到该键持有方，且每个持有方对该键右集合恰好见到一次；
- 全量广播下每个右行在每个 Worker 恰有一副本；
- 台账字节、投递条数与 `Cost`/`WorkerCosts` 完全对账。

## 验证

```bash
go test ./...                 # 全部测试
go test -race ./...           # 并发竞态检测
go run ./cmd/skewjoin-demo    # 90% 单键负载的代价表与三策略对拍演示
```

已验证的场景（`go test ./skewjoin`）：

- `TestExtremeSingleKey90`：48,000 左行中 `user_id=0` 占 90%（43,200 行），
  右表热点键仅 2 行；结果 100,800 对与单机参考零误差；FullHash 最大 Worker
  行数 43,826（行不均衡 6.29），Split-and-Broadcast 最大 6,104（不均衡 0.013，
  每 Worker 恰好 5,400 热点左行）；三种策略全部对拍一致；网络增量精确等于
  14 个额外广播副本字节。
- `TestMultiKeyMixedSkew`：三个 >30% 重键（35.0% / 32.0% / 31.0%，含
  `Null:true` 占位键）+ 20 键尾部 + 右表独有键；两阶段采样精确识别三个重键；
  211,221 对零误差；NULL 键轮询计数差 ≤ 1；广播副本数 `(5+8+3)*8=128`。
- `TestEmptyMatchSets`：右表为空、键完全不相交（0 匹配）、热点键无右匹配而
  尾部键匹配（2,000 对）、双空表，全部零误差且不丢行。
- `TestDetectorPathsAndBoundary`：采样确定性（同种子/多种子）、三种检测路径
  一致、严格 30% 边界（300/1000 不判重，301/1000 判重）。
- `TestUniformWorkloadPicksFullHash`：均匀负载自动选择全哈希，且空 HeavyKeys
  时 Split 代价与 FullHash 完全相同。
- `TestMemoryLimitAndForce`：内存硬限下的可行性过滤与强制策略。
- `TestRandomizedEquivalence`：20 组随机形状（W=1..6、随机键域、空侧、随机
  倾斜）自动选路与强制 Split 均与参考结果多重集相等。
- `TestConcurrentRepeatedRuns` + `go test -race`：并发 Worker 执行无数据竞争。
