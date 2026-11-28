Apache Kafka KIP-848 彻底废除了旧版客户端 `JoinGroup/SyncGroup` 全局停顿（Stop-the-World）重平衡协议，改为由服务端 Group Coordinator 驱动的**增量非阻塞重平衡**：整个消费组维护 `groupEpoch` 与 `targetAssignmentEpoch`，每个成员独立维护当前已持有集合 `currentAssignment`、`partitionsPendingRevocation`、`partitionsPendingAssignment` 及自身 `memberEpoch`！核心不变量是**任何分区在任意时刻绝不可同时被两个成员持有**：当新成员加入或订阅变化触发 `groupEpoch` 递增并算出新 `targetAssignment` 后，若分区 `P` 需从成员 `A` 迁往成员 `B`，Coordinator 绝不可在同一次心跳里立刻把 `P` 分配给 `B`——必须先在 `A` 的心跳响应中下发剥离指令，直到 `A` 在下一次心跳上报其当前持有分区已不含 `P`（正式完成 Revocation！）后，Coordinator 才能将 `P` 交付给 `B` 并推进 `B` 的 `memberEpoch`！更微妙的是，若成员 `A` 在撤销中途宕机超时、或提交了过时 `memberEpoch` 的偏移量，Coordinator 必须通过 `FENCED_MEMBER_EPOCH` 拦截旧提交并释放其全部挂起分区。为消息中间件协调器交付可导入的零外部依赖 Go KIP-848 服务端消费组状态机包。规则：1）维护成员状态机（`UNJOINED`/`ASSIGNING`/`RECONCILING`/`STABLE`/`UNREVOKED_PARTITIONS`/`UNRELEASED_PARTITIONS`/`FENCED`）与组级 `groupEpoch`、`targetAssignmentEpoch`；2）实现标准 `Uniform` 与 `Range` 两种粘性增量分区分配器（最小化分区迁移数，同时保证任意两成员分区数差 `<= 1`）；3）严格执行两阶段安全交接：仅当分区无任何其他成员持有或处于 `pendingRevocation` 时才分配给目标成员，成员在心跳上报当前持有分区集与 `memberEpoch` 时触发精准状态迁移与阻塞成员唤醒；4）实现 `OffsetCommit` 的 `memberEpoch` 隔离校验（拒绝 `epoch < currentMemberEpoch` 或未持有目标分区的提交）、静态成员（`instanceId`）接管替换旧 `memberId`（保持分区零迁移！）以及会话超时自动驱逐与分区释放。验收覆盖分区 `A -> B` 跨心跳严格互斥交接、撤销中途 `A` 超时自动释放给 `B`、过时 `memberEpoch` 偏移量提交拦截、静态成员 `instanceId` 无缝接管零迁移以及连续两次成员变更期间 `targetAssignment` 覆盖重算无死锁。

## 实现

包名 `kip848`，根目录即可导入，无任何第三方依赖。核心入口是
`NewCoordinator` / `NewGroupCoordinator`。

```go
group := kip848.NewGroupCoordinator("orders-group",
    kip848.WithStrategy(kip848.Uniform),
    kip848.WithTopics(map[string]int{"orders": 6}),
)

joined, err := group.Join(kip848.JoinRequest{
    MemberID: "consumer-a",
    Topics:   []string{"orders"},
})

hb, err := group.Heartbeat(kip848.HeartbeatRequest{
    MemberID:        joined.MemberID,
    MemberEpoch:     joined.MemberEpoch,
    OwnedPartitions: kip848.NewPartitionSet(), // 首次心跳上报空集
})
// hb.Assignment 是当前已交付集合；hb.Revoked 是必须在下次心跳前撤销的集合。

_, err = group.OffsetCommit(kip848.OffsetCommitRequest{
    MemberID:    joined.MemberID,
    MemberEpoch: hb.MemberEpoch,
    Offsets:     map[kip848.TopicPartition]int64{{Topic: "orders", Partition: 0}: 100},
})
```

### 交接规则

- 每次成员关系、订阅或主题分区数变化都会推进 `groupEpoch` 和
  `targetAssignmentEpoch`，并基于成员**当前实际持有集合**重算目标分配。
- 目标成员只能获得其他活动成员均未持有的分区；被旧成员持有的分区进入
  `partitionsPendingAssignment`，对应旧成员进入
  `UNREVOKED_PARTITIONS`。
- 旧成员心跳上报的 `OwnedPartitions` 是撤销完成的唯一依据。只有该集合
  不再包含分区后，Coordinator 才把分区从旧成员移出并在同一调用内尝试交付
  给目标成员。
- 同一目标中安全可交付的分区会即时增量交付，不会因为另一个分区仍被阻塞
  而整体停顿。
- 心跳可携带落后于 Coordinator 的 `memberEpoch`，以便完成撤销；但
  `OffsetCommit` 必须严格等于当前 `memberEpoch`，否则返回
  `FENCED_MEMBER_EPOCH`。

### 状态含义

| 状态 | 含义 |
| --- | --- |
| `ASSIGNING` | 已有目标，但首个安全分配尚未交付 |
| `RECONCILING` | 已交付新 epoch，等待成员心跳确认 |
| `STABLE` | 当前持有集合与目标完全一致且已确认 |
| `UNREVOKED_PARTITIONS` | 仍持有目标之外的分区，等待撤销 |
| `UNRELEASED_PARTITIONS` | 目标中仍有分区被旧成员持有、尚未释放 |
| `FENCED` | 已被静态接管、离开或超时，拒绝后续写入 |

### 分配器

- `UniformAssignor`：全局均衡，优先保留现有归属，只为达到
  `maxLoad-minLoad <= 1` 移动最少分区。
- `RangeAssignor`：按成员 ID 顺序分配连续区间，使用动态规划求单主题最小
  迁移数；多主题时再以最小代价调整每个成员获得的额外分区，保证同构订阅下
  总负载差不超过 1。

`WithAssignor` 可注入自定义 `Assignor`；Coordinator 会校验覆盖性、去重并
修复缺失分区。

### 静态成员与超时

相同 `InstanceID` 以新 `MemberID` 加入时，旧成员立即进入 `FENCED`，其
`currentAssignment`、目标、epoch 和 pending 状态整体转移给新成员；成员数
和分配均不变化，因此零迁移。旧 `MemberID` 的心跳和 OffsetCommit 均被拒绝。

`Tick(now)`（无参数时使用注入时钟）会驱逐超过会话超时的成员，释放其全部
持有分区、推进组 epoch，并唤醒因这些分区而阻塞的成员。

### 可观测性

`Snapshot()` 返回深拷贝的组、成员、目标、pending 集合和已提交 offset；
`Events()` / `DrainEvents()` 提供加入、驱逐、静态接管、分区分配、撤销、
释放和阻塞成员唤醒事件。所有公开方法并发安全。

### 测试

```sh
go test ./...
go test -race ./...
```

测试覆盖严格两阶段 `A -> B` 交接、撤销中 A 超时、过时 epoch 提交拦截、
静态接管零迁移、连续两次成员变更覆盖重算、部分目标增量交付，以及随机
成员关系变化下的收敛与互斥不变量。分配器另与暴力枚举结果对比，验证
`Uniform`/`Range` 的最小迁移数。
