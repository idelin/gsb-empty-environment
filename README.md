# cooperative

零外部依赖的 Go 消费组分区分配与 KIP-429 增量协作重平衡实现。

该包提供三层能力：

- `Assignor`：约束型、通用订阅、可选机架亲和、粘性优先的分区分配算法。
- `Coordinator` / `MemberSession`：严格“先撤销，后分配”的两轮协作状态机。
- `Auditor`：世代围栏、双归属、完整覆盖与均衡收敛不变量审计。

## 数据模型

```go
type Partition struct {
    Topic string
    Index int // 0-based
}

type TopicSpec struct {
    Name           string
    PartitionCount int
    Racks          map[int][]string // 可选；分区副本所在机架
}

type Claim struct {
    Partition  Partition
    Generation int64
}

type Member struct {
    ID            string
    Subscriptions []string
    RackID        string
    Owned         []Claim
}
```

同一分区被多个活跃成员声明时，只有最高 `Claim.Generation` 是有效声明；较低世代的僵尸声明会在第一轮被撤销。最高世代并列时，以字典序较小的成员 ID 为确定性胜者。

## 分配算法

```go
topics := []cooperative.TopicSpec{
    {Name: "orders", PartitionCount: 6},
}

members := []cooperative.Member{
    {
        ID:            "consumer-a",
        Subscriptions: []string{"orders"},
        Owned: []cooperative.Claim{
            {Partition: cooperative.Partition{Topic: "orders", Index: 0}, Generation: 7},
        },
    },
    {ID: "consumer-b", Subscriptions: []string{"orders"}},
}

assignment, err := cooperative.Assign(members, topics)
```

均衡约束采用 Kafka Sticky/Constrained 的合法迁移语义：若成员 A 持有至少一个分区，且该分区主题被成员 B 订阅，则 A 与 B 的持有总数差不得超过 1。因此：

- 对任意一对可合法转移分区的成员，持有总数差不超过 1；共享订阅的均衡组通常收敛到 `floor(N/k)` / `ceil(N/k)`。
- 完全不可互相迁移的异构订阅链允许保留必要偏斜，不做无意义的强制迁移。
- 在满足均衡的全部方案中，优先最大化保留原持有分区，即最小化迁移数。
- `RackAware=true` 时，在迁移数相同的方案中优先选择成员 `RackID` 出现在分区副本机架集合内的方案，并以成员 ID、主题名和分区号做确定性决胜。

可使用 `Evaluate` 获取迁移数、机架命中数和成员负载：

```go
result, err := (cooperative.Assignor{RackAware: true}).Evaluate(members, topics)
```

## 两轮协作协议

```go
coordinator := cooperative.NewCoordinator(topics, cooperative.Assignor{})

session, err := coordinator.Join(member, cooperative.MemberCallbacks{
    OnPartitionsRevoked: func(partitions []cooperative.Partition) error {
        // 提交位点：此时仍持有这些分区。
        return nil
    },
    OnSecondJoin: func() error {
        // 第一轮撤销完成，触发第二次 JoinGroup。
        return nil
    },
    OnPartitionsAssigned: func(partitions []cooperative.Partition) error {
        // 仅第二轮新增分区会进入此回调。
        return nil
    },
})
```

`Coordinator.Rebalance(ctx)` 的执行顺序固定为：

1. 计算目标分配 `target`。
2. 第一轮只保留 `owned ∩ target`；仅对 `owned - target` 触发 `OnPartitionsRevoked`。
3. 等待全部撤销回调完成，触发 `OnSecondJoin`。
4. 确认所有待迁分区已无人持有，再按 `target` 原子分配第二轮分区。

结果中的关键字段：

- `Target`：算法目标分配。
- `FirstRound`：第一轮实际保留集合，绝不包含待迁入分区。
- `Revoked`：各成员第一轮撤销集合。
- `Assigned`：各成员第二轮新增分区集合。
- `Final`：两轮结束后的最终归属。
- `Rounds` 恒为 `2`，`SecondJoin` 表示第二次 JoinGroup 屏障已执行。

也可只生成计划而不执行状态机：

```go
plan, err := cooperative.PlanCooperativeRebalance(members, topics,
    cooperative.Assignor{RackAware: true})
```

## 不变量审计

```go
auditor := cooperative.Auditor{RackAware: true}

err := auditor.CheckClaims(members, topics)                // 世代围栏后的声明
err = auditor.CheckOwnership(assignment, members, topics)  // 禁止双归属
err = auditor.CheckConvergence(final, members, topics)     // 完整、均衡、合法
```

`InvariantError` 可通过 `errors.Is(err, cooperative.ErrInvariantViolation)` 识别。`AuditConvergence` 会拒绝：

- 同一分区归属两个活跃成员；
- 有订阅者但未被分配的分区；
- 分配给未订阅该主题的成员；
- 仍存在可合法迁移但负载差大于 1 的均衡缺陷。

## 验证

```bash
go test ./...
go vet ./...
go test -race ./...
```

单元测试覆盖异构订阅均衡、不可迁移偏斜下零迁移、高世代胜出、机架亲和最小迁移、多步机架改进、严格两轮回调顺序、僵尸成员清理以及扩缩容/订阅变更全过程审计。
