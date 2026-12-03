# Descheduler 重平衡规划包

云原生集群在长期运行扩缩容与节点重启后会出现严重负载不均与拓扑分布倾斜，需要 Descheduler 按周期从现状集群中挑选可驱逐 Pod 交由调度器重新放置，但盲目驱逐常引发级联震荡、击穿 PDB 最小可用数或把 Pod 驱逐到无处可落地的死锁状态。本项目为集群编排器实现可导入的 Go Descheduler 重平衡规划包（仅用标准库），协同执行 `LowNodeUtilization`、`RemovePodsViolatingNodeTaints` 与 `RemovePodsViolatingTopologySpreadConstraint`，并内置 PDB、配额、豁免和目的地容量预检。

核心包位于模块根目录，也可通过 `prescreen.local/ps-6d43ac24c3/descheduler` 导入。

## 快速开始

```go
package main

import (
	"fmt"

	"prescreen.local/ps-6d43ac24c3/descheduler"
)

func main() {
	cluster := descheduler.Cluster{
		Nodes: []descheduler.Node{
			{Name: "node-a", Allocatable: descheduler.Resources{CPU: 4, Memory: 8}},
			{Name: "node-b", Allocatable: descheduler.Resources{CPU: 8, Memory: 16}},
		},
		Pods: []descheduler.Pod{
			{Name: "p1", Namespace: "default", NodeName: "node-a", Requests: descheduler.Resources{CPU: 1, Memory: 1}},
			{Name: "p2", Namespace: "default", NodeName: "node-a", Requests: descheduler.Resources{CPU: 1, Memory: 1}},
			{Name: "p3", Namespace: "default", NodeName: "node-a", Requests: descheduler.Resources{CPU: 1, Memory: 1}},
			{Name: "p4", Namespace: "default", NodeName: "node-b", Requests: descheduler.Resources{CPU: 1, Memory: 1}},
		},
		PodDisruptionBudgets: []descheduler.PodDisruptionBudget{{
			Name:         "default-pdb",
			Namespace:    "default",
			MinAvailable: 2,
		}},
	}

	cfg := descheduler.DefaultConfig()
	cfg.LowNodeUtilization.LowThresholds = descheduler.ResourceThresholds{CPU: 20, Memory: 20}
	cfg.LowNodeUtilization.HighThresholds = descheduler.ResourceThresholds{CPU: 60, Memory: 60}

	plan, err := descheduler.Plan(cluster, cfg)
	if err != nil {
		panic(err)
	}
	for _, eviction := range plan.Evictions {
		fmt.Printf("evict %s/%s from %s -> %s (%s)\n",
			eviction.Namespace, eviction.PodName, eviction.NodeName,
			eviction.TargetNode, eviction.Strategy)
	}
}
```

## 语义

### 水位阈值

- `ResourceThresholds` 接受百分比 `20` 或小数 `0.2`，两种写法都表示 20%。
- 低于低水位的节点是候选目的地；高于高水位的节点是候选来源。只有同时存在来源与可承接的目的地时，`LowNodeUtilization` 才会产生驱逐。
- 目的地预检同时检查资源容量和放置后的高水位，避免刚搬过去又把目标节点推到过载。
- 低水位策略只会选择对当前过载维度有实际贡献的非豁免 Pod。

### 拓扑与污点

- `RemovePodsViolatingNodeTaints` 对未容忍 `NoSchedule`/`NoExecute` 污点的 Pod 产生驱逐；`PreferNoSchedule` 默认不作为违规。
- `RemovePodsViolatingTopologySpreadConstraint` 按命名空间和标签选择器统计所有符合条件的拓扑域（包括空域），每次从最高负载域向最低负载域迁移一个 Pod，并按迁移后的域计数收敛到 `maxSkew`。例如 `[4,4,1]` 只需两次迁移即可达到 `[3,3,3]`，不会按“直接减少到阈值”的错误口径多驱逐两个 Pod。
- 支持 Pod 级与 Cluster 级约束，字段 `TopologyConstraints` 与 Kubernetes 风格的 `TopologySpreadConstraints` 均可使用。
- 默认只处理硬约束（`DoNotSchedule`）；设置 `TopologySpread.IncludeSoftConstraints` 可处理 `ScheduleAnyway`。
- 目标域必须存在可承接该 Pod 的节点；无法恢复或目的地容量不足时停止并记录 `BlockedEviction`/警告，而不是制造 Pending。

### 安全闸

- `Limits.MaxPerNode`、`Limits.MaxPerNamespace` 和可选的 `Limits.MaxTotal` 跨所有策略累计生效。
- PDB 会按选择器实时计算健康 Pod 余量；每次计划驱逐都从 `DisruptionsAllowed` 中扣减，任一重叠 PDB 没有余量即拦截。支持绝对值与百分比 `minAvailable`/`maxUnavailable`，也可直接提供 PDB 状态中的 `DisruptionsAllowed`。
- `DaemonSet`、`MirrorPod`、本地存储 Pod、显式 `Critical` Pod 以及 `Priority >= CriticalPriority`（默认 `2000000000`）的 Pod 永久豁免。
- 每个候选驱逐都会做目的地预检：节点可调度、污点可容忍、`NodeSelector` 匹配、CPU/内存/Pod 槽位充足；找不到安全目的地时返回 `BlockedEviction`，不会生成可能导致 Pending 的驱逐。
- 同一次规划内所有策略共享已选集合，防止重复选择；周期任务可使用 `NewPlanner(cfg)`，通过 `CooldownCycles` 避免同一 Pod 在连续周期被反复驱逐。

`Result.Blocked` 与 `Result.Warnings` 保留被 PDB、配额、冷却期、目标死锁等拦截的原因，便于编排器审计与指标上报。

## 验证

```bash
go test ./...
go vet ./...
```
