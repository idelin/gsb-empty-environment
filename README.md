用户态 IPv6 协议栈与容器网络数据面必须严格按 RFC 4861（Neighbor Discovery for IP version 6, NDP）维护邻居缓存（Neighbor Cache），以替代 IPv4 ARP 完成链路层地址解析、不可达检测（NUD）与重复地址检测（DAD），一旦状态机跃迁或 `Override`/`Solicited`/`Router` 标志处理出错就会造成单向黑洞或邻居表投毒。请仅用 Go 标准库为 IPv6 网络层实现可导入的 NDP 邻居缓存与状态机包。需完整覆盖：1）五态邻居缓存状态机（`INCOMPLETE`、`REACHABLE`、`STALE`、`DELAY`、`PROBE`）：首次发送至未知邻居时建 `INCOMPLETE` 条目、按有界队列缓存待发数据报（满载丢最旧包）并向 Solicited-Node 组播地址 `ff02::1:ffXX:XXXX` 周期发送最多 `MAX_MULTICAST_SOLICIT` 次 NS（超时全部失败则删除条目并上报 ICMPv6 Destination Unreachable）；2）`Neighbor Advertisement (NA)` 精确标志位裁决：区分 `Override (O)`、`Solicited (S)` 与 `Router (R)` 三位组合——`INCOMPLETE` 收到含 Target Link-Layer Address 选项的 NA 时，若 `S=1` 转 `REACHABLE` 并立即冲刷全部缓冲包，若 `S=0` 转 `STALE`；已解析状态下若链路地址变化且 `O=0`，仅在 `REACHABLE` 时降级为 `STALE` 且绝不更新 MAC；仅当 `O=1` 时更新 MAC 并按 `S` 位决定 `REACHABLE` 或 `STALE`；3）邻居不可达检测（NUD）：发包命中 `STALE` 条目时立即放行发包并转入 `DELAY`，`DELAY_FIRST_PROBE_TIME` 后若未获上层前向可达确认（Reachability Confirmation）则进入 `PROBE` 发单播 NS，连续 `MAX_UNICAST_SOLICIT` 次无应答即删除条目；4）无状态 unsolicited NS 源链路地址选项触发 `STALE` 更新与 `IsRouter` 标志从 `true -> false` 变化时的默认路由器列表联动摘除。测试须覆盖全部 `O/S/R` 标志真值表、有界待发队列冲刷、NUD 探测超时回收与 Solicited-Node 组播地址计算。

## 实现

可导入包位于 `ndp`，仅依赖 Go 标准库。

```go
import "prescreen.local/ps-0c92ced42a/ndp"
```

核心 API：

- `NewNeighborCache(ndp.Config)` / `Send`：未解析时建立 `INCOMPLETE` 条目并缓存数据报；`STALE` 命中立即发包并进入 `DELAY`。
- `ReceiveNA` / `ReceiveNS`：按 RFC 4861 的 `R/S/O` 位、TLLA、SLLA 与状态规则更新缓存。
- `ReachabilityConfirmed`：上层确认前向可达后进入 `REACHABLE`。
- `Tick` / `TickAt` 或 `Start`：推进 `REACHABLE`、`DELAY`、`PROBE` 与组播 NS 重传计时器。
- `ParseNeighborAdvertisement` / `MarshalNeighborAdvertisement` 与 NS 对应函数：标准库下的 ICMPv6 ND 消息编解码。
- `NewDAD`：从 `::` 向 Solicited-Node 组播地址发送 DAD NS，并检测竞争 NS/NA。

数据面通过 `Config.SendData` 接收 `(target, link-layer address, packet)`；
`Config.SendSolicitation` 接收带目标、目的地址、单播标志与重试序号的 NS。
无法完成地址解析的缓冲包回调 `OnDestinationUnreachable`，NUD 失败回调
`OnNeighborUnreachable`，路由器降级回调 `OnRouterRemoved`。

测试使用 `ManualClock`，无需真实等待：

```bash
go test ./...
go test -race ./...
```
