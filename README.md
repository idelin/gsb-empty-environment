为可观测性 AIOps 基础设施实现可导入的 Go 分布式调用图异常归因与根因排序核心包（零外部依赖）。组件接收带时间戳的有向调用依赖图（含节点错误率、P99 延迟偏离度、饱和度指标以及各节点近期的发布/配置变更事件），在存在循环依赖（强连通分量 SCC）、级联超时与扇入扇出重试放大的微服务拓扑中，识别最可能的根因节点集合。算法先对异常子图执行 Tarjan 强连通分量缩点与时间因果过滤（剔除异常发生时间晚于上游告警的下游噪声边），再结合沿反向调用链的随机游走/置信传播得分与变更时间窗衰减先验，同时惩罚纯传播型中间节点（其错误全部由下游错误边解释、自身延迟增量与饱和度无异常），输出带可解释证据链的 Top-K 根因排序（相同得分按节点 ID 字典序确定性决胜）。通过构造链式级联、扇入放大、环状调用与双根因并发故障图测试验证排序准确性、时间因果过滤与环路无死循环。

---

## 实现概览

核心包位于模块根目录，包名 `rca`，仅依赖 Go 标准库，无 `go.sum`、无外部依赖：

- `types.go`：`Graph` / `Node` / `Edge` / `ChangeEvent` / `Config` 输入与调参定义。
- `signals.go`：错误率 / P99 偏离 / 饱和度的 Warn-Crit 斜坡归一、变更时间窗指数衰减先验、时间因果序得分。
- `tarjan.go`：Tarjan SCC（确定性遍历顺序）与 SCC 缩点 DAG。
- `analyze.go`：归因主管线、时间因果过滤、带重启随机游走（RWR/置信传播，步数上限保证终止）、纯传播惩罚与确定性排序。
- `evidence.go` / `result.go` / `report.go`：证据链（因果路径、逐跳权重/重试放大、时间标记、变更证据）、结果结构与文本报告。
- `rca_test.go`：链式级联、扇入重试放大、环状调用（含 500 节点大环与 5s 看门狗）、双根因并发、时间因果过滤、字典序决胜、校验与退化输入等 9 个测试。
- `cmd/rca-demo/main.go`：可运行的导入示例（`go run ./cmd/rca-demo`）。

## 导入与快速使用

```go
import "prescreen.local/ps-3c4e3c3b12"

g := &rca.Graph{
    Nodes: []rca.Node{
        {ID: "web", ErrorRate: 0.30, P99Deviation: 0.55, Saturation: 0.55,
            AnomalyAt: t0.Add(90 * time.Second)},
        {ID: "order-db", ErrorRate: 0.92, P99Deviation: 2.5, Saturation: 0.98,
            AnomalyAt: t0,
            Changes: []rca.ChangeEvent{{Time: t0.Add(-2 * time.Minute), Kind: rca.ChangeRelease}}},
    },
    Edges: []rca.Edge{
        {Caller: "web", Callee: "order-db", RetryFactor: 3},
    },
}

cfg := rca.DefaultConfig() // 可覆盖 TopK、权重、阈值、时间窗、游走参数等
cfg.TopK = 5
res, err := rca.Analyze(g, &cfg)
if err != nil { panic(err) }

for _, rc := range res.Ranked {
    fmt.Printf("#%d %s score=%.3f pure=%v\n", rc.Rank, rc.NodeID, rc.Score, rc.PurePropagation)
    for _, reason := range rc.Reasons { fmt.Println("  -", reason) }
}
fmt.Println(res.String()) // 完整确定性报告
```

## 算法与需求映射

1. **异常子图与 SCC 缩点**：按信号阈值筛出异常节点，在异常子图上运行 Tarjan；SCC 按最小成员 ID 稳定编号，环内边不参与“下游解释”惩罚，缩点 DAG 上另跑一次凝聚态游走。
2. **时间因果过滤**：对跨 SCC 的调用边 `Caller(上游告警) -> Callee(下游)`，若 `Callee.AnomalyAt > Caller.AnomalyAt + TimeTolerance` 则判定为下游噪声边并剔除，记录于 `Result.FilteredEdges`（含原因码 `time_causal_order` 与双方时间）；SCC 环内边因时间序不可严格判定而保留，由缩点/有界游走处理环路。
3. **反向调用链随机游走**：以节点严重度为重启种子，沿调用方向（告警上游 → 下游依赖，即故障传播的反方向回溯根因）做重启随机游走，迭代至 `ConvergenceEps` 或 `MaxWalkSteps` 上限，环图必然终止。
4. **变更衰减先验**：以节点 `AnomalyAt` 为锚点（无时间戳时用 `Config.Now`），窗口内变更按 `exp(-ln2·age/HalfLife)` 衰减；晚于异常发生的变更不计因果。
5. **纯传播惩罚**：`ExplainFraction = Σ 边权·下游错误分量 / Σ 跨 SCC 出边权`；惩罚系数 `1 - PenaltyStrength·ExplainFraction·(1 - max(延迟分量, 饱和分量))`，并对满足高解释比且自身延迟/饱和分量极低的节点标记 `PurePropagation`。
6. **融合排序与决胜**：`Score = 归一化加权(游走归一 0.30, 内在异常 0.35, 变更先验 0.20, 时间因果 0.15) × 惩罚系数`；排序为分数降序、`NodeID` 字典序升序，输出 `TopK` 与全量 `Result.All`，每个候选带分数分解与证据链。

## 验证

```bash
go build ./...
go vet ./...
go test ./... -count=1          # 9 个场景/行为测试
go test -race . -count=1        # 竞态检测
go run ./cmd/rca-demo           # 链式级联 + 环状调用演示报告
```

测试覆盖：链式级联根因定位（`web->gateway->order->mysql` 证据链、纯传播标记）、扇入 4 调用方 × 3x 重试放大选中共享 `redis`、三环调用 1 个 SCC 且 5s 看门狗/500 节点大环无死循环、双根因（支付发布 + 搜索配置）Top-2 集合与强弱次序、晚于上游告警的下游噪声边被过滤且不进证据链、对称双根因分数位级相等并按 ID 决胜、非法输入与全健康图退化处理、跨运行确定性。
