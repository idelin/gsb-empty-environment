# IGMPv3 路由器状态机

零外部依赖的 Go 包，实现 RFC 3376 三层组播路由器控制面的源过滤状态机、查询调度、查询器选举和 IGMPv1/v2 兼容模式。一个 `Router` 对应一个接口；多接口场景可每接口创建一个实例。包名：

```go
import igmp "prescreen.local/ps-52670e2501"
```

## 核心模型

每个组 `G` 维护唯一状态：

```text
(FilterMode, GroupTimer, SourceList)
```

`EXCLUDE` 状态严格区分两个不相交集合：

- `X`：源定时器 `> 0`，至少有一个主机请求接收，按兼容规则需要继续转发。
- `Y`：源定时器 `== 0`，已被排除，`(S,G)` 应剪枝。

`INCLUDE` 状态只有运行源定时器的源集合。`GroupTimer` 仅用于 `EXCLUDE`；到期时若有 `X` 则转为 `INCLUDE(X)`，否则删除组状态。

## 使用方式

```go
group := igmp.MustParseSource("239.1.1.1")
s1 := igmp.MustParseSource("192.0.2.1")
s2 := igmp.MustParseSource("192.0.2.2")

r := igmp.NewRouter(igmp.Config{
    RouterAddress:      igmp.MustParseSource("192.0.2.254"),
    RobustnessVariable: 2,
})

// 主机报告 INCLUDE {s1}
r.ProcessRecord(group, igmp.GroupRecord{
    Type:    igmp.RecordModeIsInclude,
    Sources: []igmp.Source{s1},
})

// 立即需要发送的查询；重传查询由 Advance 返回
queries := r.ProcessRecord(group, igmp.GroupRecord{
    Type:    igmp.RecordBlockOldSources,
    Sources: []igmp.Source{s2},
})

due := r.Advance(30 * time.Second)

// (S,G) 与 (*,G) 转发/剪枝决策
forwardS1 := r.ShouldForward(s1, group)
forwardGroup := r.ShouldForwardGroup(group)
```

时间使用虚拟时钟。`Advance`/`AdvanceTo` 推进时钟、处理组/源/兼容/查询器定时器，并返回该区间内到期的重传查询和查询器接管查询。`Start` 发送启动查询突发；周期通用查询可由接入方在 `QueryInterval` 到期时调用 `SendGeneralQuery`。

## RFC 3376 §6.4 转移

以下 12 条路径均已实现（`+` 并集、`-` 差集、`*` 交集）：

```text
INCLUDE(A)    IS_IN(B)   INCLUDE(A+B)                 (B)=GMI
INCLUDE(A)    IS_EX(B)   EXCLUDE(A*B, B-A)            (B-A)=0, Del(A-B), GT=GMI
INCLUDE(A)    TO_IN(B)   INCLUDE(A+B)                 (B)=GMI, Q(G,A-B)
INCLUDE(A)    TO_EX(B)   EXCLUDE(A*B, B-A)            (B-A)=0, Del(A-B), Q(G,A*B), GT=GMI
INCLUDE(A)    ALLOW(B)   INCLUDE(A+B)                 (B)=GMI
INCLUDE(A)    BLOCK(B)   INCLUDE(A)                   Q(G,A*B)

EXCLUDE(X,Y)  IS_IN(A)   EXCLUDE(X+A, Y-A)            (A)=GMI
EXCLUDE(X,Y)  IS_EX(A)   EXCLUDE(A-Y, Y*A)            (A-X-Y)=GMI, Del(X-A), Del(Y-A), GT=GMI
EXCLUDE(X,Y)  TO_IN(A)   EXCLUDE(X+A, Y-A)            (A)=GMI, Q(G,X-A), Q(G)
EXCLUDE(X,Y)  TO_EX(A)   EXCLUDE(A-Y, Y*A)            (A-X-Y)=GroupTimer, Del(X-A), Del(Y-A), Q(G,A-Y), GT=GMI
EXCLUDE(X,Y)  ALLOW(A)   EXCLUDE(X+A, Y-A)            (A)=GMI
EXCLUDE(X,Y)  BLOCK(A)   EXCLUDE(X+(A-Y), Y)          (A-X-Y)=GroupTimer, Q(G,A-Y)
```

`Send Q(G,A)` 将其中定时器大于 `LMQT` 的源压低到 `LMQT`，立即发送一次查询，再按 `LMQI` 调度 `LMQC-1` 次重传。重传时按源当前定时器分片：`> LMQT` 的源放入 `S=1` 查询，其余放入 `S=0` 查询。

## S 标志

- 收到 `S=0` 的组查询：组定时器大于 `LMQT` 时压低到 `LMQT`。
- 收到 `S=0` 的组+源查询：列出的运行源定时器大于 `LMQT` 时压低到 `LMQT`。
- 收到 `S=1` 查询：只进行查询器选举/版本处理，不压低组或源定时器。
- 查询器自身首次发送前先压低本地定时器，所以首个查询为 `S=0`；后续重传依据期间的报告刷新情况动态设置 `S`。

## 查询器选举与兼容

- 每个接口配置 `RouterAddress`；只有低于本机地址的查询器会阻止本机当选。
- `Other Querier Present Timer` 到期后自动接管，并返回启动通用查询。
- IGMPv1/v2 主机报告会把该组立即置为兼容模式（`EXCLUDE {}`，源过滤被忽略），并启动 `Older Version Host Present Timer`。定时器到期后恢复接受 IGMPv3 报告。
- IGMPv1/v2 查询器存在时，接口记录 `Older Version Querier Present Timer`，发出的查询使用相应旧版本格式；组+源查询降级为组查询。

## 验证

```sh
go test -race ./...
go vet ./...
```
