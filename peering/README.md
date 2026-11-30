# peering — 归置组 Peering 决策状态机

拓扑变更后，PG 进入 Peering：主 OSD 必须结合历史活跃区间（Past Intervals）
判断“已对客户端确认提交的写入”是否还可能在活着的 OSD 上，选出权威日志，并为每个
落后或分歧的副本算出精确的修复动作。

本包把这段决策实现为**纯函数** `peering.Run(Input)`：不改状态、不做 I/O，
相同输入永远得到相同输出（排序与并列决胜全部确定化），可直接嵌入集群协调层的
循环、重放或单测。

```go
res, err := peering.Run(peering.Input{
    Epoch:  12,
    Up:     []peering.OSDID{1, 2, 3},
    Acting: []peering.OSDID{1, 2, 3},
    MinSize: 2,
    PastIntervals: []peering.Interval{
        {Start: 1, End: 12, Acting: []peering.OSDID{1, 2, 3}, MaybeWentRW: true},
    },
    Infos: infos, // map[OSDID]PgInfo，只包含可联系的 OSD
    Logs:  logs,  // map[OSDID][]LogEntry，按版本升序
})
if err != nil {
    return err // 输入不合法（ValidationError 会列出全部问题）
}
if !res.Active() {
    return fmt.Errorf("pg incomplete: %v", res.Reasons)
}
```

## 输入

| 字段 | 含义 |
| --- | --- |
| `Epoch` | 当前正在 peering 的纪元 |
| `Up` / `Acting` | 当前 up 集与 acting 集（acting ⊆ up） |
| `MinSize` | 判定“已提交”所需的最小副本数 |
| `PastIntervals` | 有序历史区间 `[Start, End)`，含 acting 集与 `MaybeWentRW` |
| `Infos` | 每个**可联系** OSD 上报的 `last_update` / `last_complete` / `log_tail` / `last_epoch_started` |
| `Logs` | 有序日志条目：版本 `(epoch, seq)`、对象名、操作类型、前版本 |

`MaybeWentRW` 只对真正可能满足过 `rw_interval` 的区间为真；只有这些区间才可能
产生客户端已确认的写入。

## 判定顺序

**1. 历史完整性（先于一切日志推理）**

对每个 `MaybeWentRW` 区间，取其 acting 集中仍可联系的成员：

- 一个都不剩 → 该区间确认过的写入可能只存在于已失联的 OSD 上，无法证明不丢数据，
  返回 `StateIncomplete` 并给出对应区间，拒绝激活。
- 还有存活成员 → 权威日志必须覆盖到这些成员 `last_update` 的最小值（“floor”）。
  若某成员的全部历史都已被另一个存活 OSD 的 `last_complete` 覆盖，它不携带独有
  数据，会走正常 backfill，因此不参与 floor 计算。

**2. 权威日志**

候选必须同时满足：

1. 是 acting 集中可联系的成员；
2. `log_tail ≤ floor`，且 `last_update`/`last_complete` 至少有一个能达到 floor；
3. 覆盖全部**可证明已提交**的版本，且内容一致。可证明已提交 = 至少 `min_size`
   个可联系 OSD 报告了完全相同的条目；或该版本落在某 OSD 的 `last_complete` 前缀内。

在有效候选中选 `last_update` 最大者（Ceph 规则），并列时依次比较
`last_epoch_started` 更大、`log_tail` 更小（日志更长）、OSD id 更小。
因为候选必须覆盖“`last_epoch_started` 之后的全部提交”，落后的日志即使
`last_update` 更大也会被拒绝，这正是旧主未提交尾巴会被新主接管的原因。

**3. 副本修复**

每个其余 acting 副本与权威日志按版本**逆序**比对：

- 分歧点 = 两侧都存在且完全相同的最高版本；日志是追加型的，分歧点之上就是不同分支。
- `Divergent`：副本持有、权威不持有或内容不同的条目（严格高于分歧点），
  必须回滚；`Rollbacks` 给出对象级结果——恢复到该对象**最旧**分歧条目的
  `PriorVersion`，若前版本为空则删除对象；`Repull` 表示权威对同一对象另有版本，
  回滚后需要重新拉取。
- `Missing`：权威持有、副本缺失或内容不同的对象版本表，按对象取最高版本
  （拉取最高版本即可覆盖中间版本），已进入副本 `last_complete` 前缀的版本不会重复拉取。
- `ModeBackfill`：权威 `log_tail` 已高于副本 `last_update`，日志无法回放，
  必须整段重新复制；此时 `Divergent`/`Missing` 仅作审计信息。

## 输出

`Result` 包含 `State`、`Authority`、`Replicas`（不含权威自身）、`Unreachable`、
`Committed` 与 `Report()`（可读文本，便于日志与测试失败信息）。
所有切片都有稳定顺序，`Result` 支持 JSON 往返。

## 不变量

验收测试 `fault_test.go` 用多区间脑裂与连续掉盘序列逐步校验：

> 只要 `Run` 返回 `StateActive`，权威日志就能产出每一条客户端已确认的写入。

拒绝激活（`StateIncomplete`）永远是安全答案：PG 不对外服务，因此不会“悄悄丢数据”。

## 测试

```
go test ./...          # 单元 + 验收场景
go test -race ./...    # 纯函数，无并发状态
```

覆盖场景：全同步激活、历史区间全灭判 incomplete、部分世代全灭、旧主未提交分歧日志
回滚、日志尾部截断触发 Backfill、多副本差异的精确 Missing 集、删除对象、
全新 acting 集掩盖真实数据、权威并列决胜、确定性、JSON 往返、输入校验。
