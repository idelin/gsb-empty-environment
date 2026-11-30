# scheduler

零外部依赖的 Go 调度核心，覆盖：

- 多维资源装箱：任意扩展资源名，统一使用 `ResourceList map[string]int64`。
- Taints/Tolerations、node selector、required/preferred node affinity。
- required/preferred Pod 亲和与反亲和，包含已预留 Gang 成员的反向硬约束检查。
- `TopologySpreadConstraints`：按拓扑域精确计数，包含当前计数为 0 的空域，支持 `DoNotSchedule` 与 `ScheduleAnyway`。
- 原子 Gang 调度：所有待调度成员都存在完整合法放置时才提交，失败回滚零残留。
- PDB 感知抢占：只驱逐严格低优先级 Pod，硬校验 `healthy - evicted >= minAvailable`，按确定性代价排序。

模块导入路径：`prescreen.local/ps-0ea2968701`。

## 数据模型

资源数量是整数，单位由调用方决定，例如 CPU 用 milli-core、内存用 byte、GPU 用整卡数量。

```go
type Node struct {
    Name          string
    Labels        map[string]string
    Allocatable   ResourceList
    Allocated     ResourceList // 非 Pod 固定开销
    Taints        []Taint
    Unschedulable bool
}

type Pod struct {
    Name, Namespace string
    Labels          map[string]string
    Priority        int32
    Resources       ResourceList
    NodeName        string // 非空表示已分配并占用资源
    GroupName       string
    Tolerations     []Toleration
    NodeSelector    map[string]string
    Affinity        *Affinity
    TopologySpreadConstraints []TopologySpreadConstraint
    Terminating     bool
}

type Cluster struct {
    Nodes      []Node
    Pods       []Pod
    PDBs       []PodDisruptionBudget
    Namespaces map[string]map[string]string
}
```

`Cluster.Clone()` 是深拷贝。单 Pod、Gang 和抢占提交都在副本上计算，成功后才替换原快照。

## 单 Pod 调度

```go
cluster := &scheduler.Cluster{ /* snapshot */ }
placement, err := cluster.SchedulePod(pod)
```

`PlanPod` 只计算不提交；`FilterNodes` 返回通过全部硬过滤的节点（按评分降序）；
`ScoreNode` 可查询单个合法节点的软评分。

## 原子 Gang

```go
group := scheduler.PodGroup{
    Name:      "training-job",
    MinMember: 4,
    Pods:      pendingPods,
}
result, err := cluster.ScheduleGang(group)
```

只有每个待调度成员都能在当前快照中找到合法节点时，整组才写入快照。Gang 搜索会逐成员加入临时占用，
因此资源、反亲和、拓扑分布都能看到前面成员的预留结果。任一成员失败时原 `Cluster` 完全不变。
`MinMember` 是 Gang 成立阈值；调用方提供的待调度成员必须全部可放置。

## 拓扑分布

拓扑域来自快照中带 `TopologyKey` 且通过节点选择/亲和及硬污点过滤的节点。每个域从 0 开始计数，
所以空域不会被遗漏。放置后对全部域计算：

```text
max(domainCount) - min(domainCount) <= maxSkew
```

`DoNotSchedule` 违规直接过滤节点；`ScheduleAnyway` 保留节点，并按超出的 skew 扣软分。
`Cluster.TopologySpreadStatus` 可用于诊断具体域计数。

## PDB 感知抢占

```go
plan, err := cluster.PlanPreemption(highPriorityPod)
// 或
plan, err = cluster.PlanGangPreemption(group)
if err == nil {
    err = cluster.ApplyPreemptionPlan(plan)
}
```

规划规则：

1. 仅允许优先级严格低于抢占者的 Pod 成为 victim；Gang 使用组内待调度成员的最低优先级。
2. 对每个受影响的 PDB 校验 `healthy - evicted >= minAvailable`。
3. 在移除 victim 后的完整快照上重新执行全部硬约束和 Gang 原子放置。
4. 按以下字典序选最优集合：
   - 受影响的 PDB 数量最少；
   - victim 最高优先级最低；
   - victim 数量最少；
   - victim `namespace/name` 字典序最小。

`PreemptionPlan` 是纯计划，应用前不会移除任何 Pod。

## 测试

```bash
go test ./...
go vet ./...
```

测试覆盖空拓扑域 `maxSkew` 陷阱、Gang 差一成员原子回滚、反亲和与已预留成员联动、
Gang 拓扑增量计数、多 PDB 下的最优抢占，以及多维资源、污点容忍和软亲和评分。
