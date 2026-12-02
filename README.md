# Pod 亲和与反亲和过滤打分包（Go，仅标准库）

模块 `prescreen.local/ps-cff52e62a0` 提供可导入的 Go 包，完整实现云原生调度器中
`RequiredDuringSchedulingIgnoredDuringExecution` 硬过滤与
`PreferredDuringSchedulingIgnoredDuringExecution` 加权打分，覆盖
`labelSelector`、`topologyKey`、`namespaces` + `namespaceSelector` 组合作用域
（含跨命名空间）、`matchLabelKeys`/`mismatchLabelKeys` 滚动更新版本隔离，
以及过滤阶段的**双向对称性核验**。

## 原始任务

> 容器调度器在放置带 `PodAffinity` 与 `PodAntiAffinity` 规则的 Pod 时，必须同时检查
> “新 Pod 自身约束”与“集群已有 Pod 的双向反亲和约束”（对称性），一旦忽略现有 Pod
> 对新 Pod 的反向排斥、命名空间选择器组合或权重归一化打分，就会把互斥副本调度到
> 同一故障域。请为云原生调度器实现可导入的 Go Pod 亲和与反亲和过滤打分包（仅用
> 标准库）。包需完整实现 Required 过滤与 Preferred 加权打分，支持 labelSelector、
> topologyKey（节点缺失该拓扑键则不满足）、namespaces 与 namespaceSelector 组合
> 作用域（含跨命名空间匹配），以及 matchLabelKeys/mismatchLabelKeys 滚动更新版本
> 隔离；过滤阶段必须双向核验：新 Pod 的 Required 亲和/反亲和须成立，且不得违反
> 节点所在拓扑域内任意已运行 Pod 声明的 Required 反亲和规则。通过双向反亲和陷阱、
> 缺失拓扑键节点、跨命名空间选择与多权重打分决胜测试验证零违约放置。

## 包布局

- 根包 `affinity`：导入路径 `prescreen.local/ps-cff52e62a0`，包含全部实现。
  - `types.go`：Kubernetes 风格 API 类型（`PodAffinityTerm`、`WeightedPodAffinityTerm`、
    `PodAffinity`/`PodAntiAffinity` 的长字段名、`Node`/`Namespace`/`Pod`/`Cluster`）。
  - `selector.go`：标签选择器（`MatchLabels` + 四种操作符）与
    `matchLabelKeys`/`mismatchLabelKeys` 选择器增强。
  - `scope.go`：`namespaces` ∪ `namespaceSelector` 作用域解析、拓扑域与 peer 收集。
  - `filter.go`：`Scheduler.Filter`，新 Pod 自身 Required 核验 + 已有 Pod 反向
    Required 反亲和核验（双向对称）。
  - `score.go`：`RawScore` 加权求和、`NormalizeScores` 0..100 归一化、`Score`/`ScoreNodes`。
  - `scheduler.go`：`NewScheduler`、`Schedule`（过滤+打分+确定性决胜）、`PlaceAll`
    顺序批量放置（每次绑定后更新快照）、`NoFeasibleNodeError`。
  - `verify.go`：`Scheduler.Verify` / `VerifyPlacement` 独立终审，返回全部硬违约。
- `podaffinity/`：导入路径 `prescreen.local/ps-cff52e62a0/podaffinity` 的镜像包，
  用类型别名与转发函数暴露同一实现，方便使用习惯的导入路径。
- `*_test.go`：场景测试与可运行 Example（`go test` 同时校验文档示例输出）。

## 快速开始

```go
import affinity "prescreen.local/ps-cff52e62a0"

cluster := &affinity.Cluster{
    Nodes: []affinity.Node{
        {Name: "zone-a", Labels: map[string]string{"zone": "a"}},
        {Name: "zone-b", Labels: map[string]string{"zone": "b"}},
    },
    Pods: []affinity.Pod{ /* 已运行 Pod，可带 Affinity 规则 */ },
    Namespaces: []affinity.Namespace{ /* 供 namespaceSelector 匹配的命名空间标签 */ },
}
sched := affinity.NewScheduler(cluster)

pod := &affinity.Pod{
    Name: "web", Namespace: "default", Labels: map[string]string{"app": "web"},
    Affinity: &affinity.Affinity{
        PodAntiAffinity: &affinity.PodAntiAffinity{
            RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{{
                LabelSelector: affinity.NewLabelSelector(map[string]string{"app": "web"}),
                TopologyKey:   "zone",
            }},
        },
    },
}

result := sched.Filter(pod, "zone-a") // Eligible=false 时含逐条 Rejection
placement, err := sched.Schedule(pod) // 先过滤全部节点，再对可行节点归一化打分
_ = placement

plan, err := sched.PlaceAll(batchPods)           // 顺序放置，快照随绑定更新
violations := affinity.VerifyPlacement(cluster)  // 独立审计，空切片即零违约
```

## 语义约定

- **拓扑域**：对术语 `topologyKey=K`，候选节点 N 的域是所有与 N 拥有相同
  `labels[K]` 值的节点。N 缺失键 K 时，该 Required 术语不可满足，节点被拒绝
  （亲和与反亲和均如此）；Preferred 术语在缺键节点上贡献 0 分。
- **新 Pod 自身核验**：Required 亲和在域内至少存在一个匹配 peer 时成立；
  Required 反亲和在域内匹配 peer 数为 0 时成立。评估时排除被调度 Pod 自身。
- **双向对称核验**：对集群中每个已激活（已绑定且非终态）Pod Q 的每条 Required
  反亲和术语，若候选节点 N 与 Q 所在节点共享该术语的拓扑键值、新 Pod 落在术语
  命名空间作用域内且匹配（含 Q 视角的 match/mismatch 增强选择器），则拒绝 N，
  拒绝原因标记为 `reverse-anti-affinity-conflict` 与规则属主。
- **命名空间作用域**：作用域 = `Namespaces` 静态列表 ∪ `NamespaceSelector`
  命中的命名空间；两者均缺省时回退为规则属主 Pod 所在命名空间；显式提供但
  未命中任何命名空间的 selector 不触发回退。空的非 nil `LabelSelector{}`
  匹配全部命名空间，因此天然支持跨命名空间。
- **版本隔离键**：`matchLabelKeys` 以规则属主 Pod 的标签值追加
  `key In (<value>)`；`mismatchLabelKeys` 追加 `key NotIn (<value>)`。
  双向核验中以“规则声明方”为属主取值，因此新旧版本可按版本标签互相隔离。
- **加权打分**：每个 Preferred 亲和术语按 `weight × 域内匹配 peer 数` 加分，
  反亲和术语减分；`NormalizeScores` 在（`Schedule` 时为可行节点、`Score` 时为
  全部节点）原始分上做 min-max 映射到 `[0,100]`，最高分恒为 100；全部同分
  时均为 100，由节点在 `Cluster.Nodes` 中的顺序确定性决胜。合法权重为 1..100，
  越界输入被钳制到 `[0,100]`。
- **确定性**：所有遍历均基于切片顺序，无 map 迭代影响决策；`go test -race` 通过。

## 测试与验证

```bash
go test ./... -count=1        # 全部场景测试 + Example + 镜像包测试
go test ./... -race           # 竞态检测
go vet ./... && gofmt -l .    # 静态检查与格式
```

关键测试与需求的对应：

- `TestBidirectionalAntiAffinityTrap` / `TestNoFeasibleNodeError`：无规则新 Pod
  被已有 Pod 的反向 Required 反亲和拦截，路由到其他故障域；终审可抓出人为错放。
- `TestMissingTopologyKeyNode` / `TestUnknownNodeAndNilPod`：缺拓扑键节点对
  Required 亲和/反亲和均拒绝。
- `TestNamespaceSelectorUnionCrossNamespace` /
  `TestExplicitNamespacesAndDefaultScope` / `TestLabelSelectorOperators`：
  `Namespaces` 与 `NamespaceSelector` 并集、跨命名空间、默认属主命名空间、空选择器。
- `TestMultiWeightScoringDecisive` / `TestWeightedSumComposition` /
  `TestPreferredAntiAffinityScoring` / `TestNormalizeScoresTable`：多权重加权
  决胜、权重合成、负分归一化与反亲和偏好。
- `TestMatchLabelKeysRollingUpdateIsolation` /
  `TestRolloutWithoutVersionKeysDeadlocks` /
  `TestMismatchLabelKeysVersionIsolation` / `TestEffectiveSelectorAugmentation`：
  滚动更新版本隔离的正向与对照（无键则死锁）及 mismatch 双向语义。
- `TestMixedBatchZeroViolationPlacement` / `TestPlaceAllStopsOnFirstInfeasibleBatch`：
  7 Pod 混合规则批量顺序放置，`VerifyPlacement` 零违约，并验证审计能发现后置错放。
- `podaffinity/alias_test.go`：备用导入路径可用性与语义一致性。

## 设计约束

- 仅使用 Go 标准库；模块无第三方依赖，离线可构建。
- 包不依赖 Kubernetes 类型，API 命名与语义对齐 `k8s.io/api/core/v1` 的
  affinity 词汇，便于把真实调度规则原样翻译为测试/仿真输入。
