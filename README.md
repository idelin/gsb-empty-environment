# scheduler

一个可导入、零外部依赖的 Go 调度框架核心包。它在不可变的多节点集群快照上联合求解：

- CPU、Memory、GPU 与任意自定义标量资源
- 污点与容忍（`NoSchedule`、`PreferNoSchedule`、`NoExecute`）
- Pod 亲和/反亲和（`Required` 与 `Preferred`）
- 多条 `PodTopologySpreadConstraints`（`DoNotSchedule`、`ScheduleAnyway`、`minDomains`）
- 抢占时的 `PodDisruptionBudget` 最小可用约束

资源使用整数表示，避免浮点不确定性：

- `ResourceCPU`：毫核（1000 = 1 核）
- `ResourceMemory`：字节
- `ResourceGPU` 与自定义资源：整数计数

## 快速使用

```go
package main

import (
	"fmt"

	scheduler "prescreen.local/ps-165b9a46a3"
)

func main() {
	nodes := []scheduler.Node{
		{
			Name:   "node-a",
			Labels: scheduler.Labels{"zone": "a", "kubernetes.io/hostname": "node-a"},
			Allocatable: scheduler.Resources{
				scheduler.ResourceCPU:    4000,
				scheduler.ResourceMemory: 8 << 30,
				scheduler.ResourceGPU:    1,
			},
		},
		{
			Name:   "node-b",
			Labels: scheduler.Labels{"zone": "b", "kubernetes.io/hostname": "node-b"},
			Allocatable: scheduler.Resources{
				scheduler.ResourceCPU:    4000,
				scheduler.ResourceMemory: 8 << 30,
			},
		},
	}

	pods := []scheduler.Pod{
		{
			Name:      "api-0",
			Namespace: "default",
			NodeName:  "node-a",
			Labels:    scheduler.Labels{"app": "api"},
			Requests:  scheduler.Resources{scheduler.ResourceCPU: 500},
		},
	}

	snapshot := scheduler.NewSnapshot(nodes, pods)
	pending := scheduler.Pod{
		Name:      "api-1",
		Namespace: "default",
		Priority:  10,
		Labels:    scheduler.Labels{"app": "api"},
		Requests: scheduler.Resources{
			scheduler.ResourceCPU:    500,
			scheduler.ResourceMemory: 256 << 20,
		},
		TopologySpreadConstraints: []scheduler.TopologySpreadConstraint{{
			MaxSkew:           1,
			TopologyKey:       "zone",
			WhenUnsatisfiable: scheduler.DoNotSchedule,
			LabelSelector: scheduler.LabelSelector{
				MatchLabels: scheduler.Labels{"app": "api"},
			},
		}},
	}

	result, err := scheduler.NewFramework().Schedule(snapshot, &pending)
	if err != nil {
		panic(err)
	}
	fmt.Println(result.Node, result.Score)
}
```

`Schedule` 返回的 `ScheduleResult.Snapshot` 是一个新快照：目标 Pod 已绑定，抢占受害者已移除。输入快照永远不会被修改。失败时返回错误，原快照同样保持不变。

## API

- `NewSnapshot(nodes, pods, opts...)` / `NewClusterSnapshot(...)`：构建不可变快照；`nodes` 和 `pods` 支持值切片或指针切片。
- `WithPDBs(...)`：附加 `PodDisruptionBudget`。
- `Snapshot.Txn()`：启动写时复制事务；`Bind`、`Evict` 修改覆盖层，`Rollback` 无副作用回滚，`Commit` 生成新快照。
- `Framework.Filter(...)`：返回可行节点及逐节点拒绝原因。
- `Framework.ScoreNodes(...)` / `Score(...)`：计算并排序节点分数。
- `Framework.Preempt(...)`：仅在无可行节点时返回最小代价抢占方案。
- `Framework.Schedule(...)`：依次执行 Filter、Score 和必要的 Preemption。

可通过 `Config.ScorePlugins` 注入自定义 `ScorePlugin`，并通过 `Config.Weights` 设置插件权重。权重小于等于零表示禁用。

## 确定性规则

1. 节点按名称字典序枚举。
2. 插件按名称字典序计算。原始分钳制到 `[0, 100]`，总分按总权重做整数归一化。
3. 总分并列时依次比较各插件的原始分（字典序），最后以节点名称升序决胜。
4. 抢占按以下优先级选择方案：受害者数量最少、同数量下总优先级代价最低、受害者键字典序最小、节点名称字典序最小。
5. 抢占搜索对每个候选节点执行精确子集搜索；可用 `Config.PreemptionSearchLimit` 设置评估上限，超限返回 `ErrPreemptionSearchLimit`。

## 测试

```sh
go test ./...
go test -race ./...
```

测试覆盖多域 `maxSkew`/`minDomains`、多条拓扑约束、`ScheduleAnyway` 打分、PDB 阻断、跨节点硬反亲和抢占、硬亲和保护、写时复制回滚和确定性重放。
