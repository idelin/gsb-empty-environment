大规模数据中心与骨干网 BGP 路由器控制面重启时，协议依靠 RFC 4724 Graceful Restart（GR）及扩展的 RFC 9494 Long-Lived Graceful Restart（LLGR）在不抖动转发平面的前提下平滑度过对端 BGP 会话重连真空期：当协商了 GR/LLGR 能力的对等体断开 TCP 连接且保留了转发状态（`F` 比特与 `ForwardingState` 合法）时，接收方不立即撤销该邻接全部路由，而是将其标记为 `Stale` 并启动短周期 `RestartTimer`；若超时仍未重连但在 `LLGR_STALE` 允许长留时间窗口内，路由器为兼容地址族赋予 `LLGR_STALE` 团体属性并在全局最佳路径选路（Best Path Selection）中赋予其最低优先级（任何正常新鲜路径甚至高 LocalPref 正常路径都严格优于 `LLGR_STALE`，而携带 `NO_LLGR` 的前缀则在阶段一超时即立刻清洗）；最终一旦会话重连且收到完整的 `End-of-RIB`（EoR）标记，或 `SelectionDeferralTimer` 届满，控制面必须立刻清扫未被新会话刷新重通告的遗留陈旧路由。请为 BGP 路由选路与高可用控制面实现可导入的 Go GR/LLGR 双阶段状态机包（仅用标准库）。包需实现：带 `F` 比特、`NO_LLGR` 与地址族独立能力协商的会话掉线过渡状态机、严格集成 RFC 9494 选路压降比对规则的 RIB 优选器、以及结合 EoR 到齐与双计时器兜底的增量过期清扫。通过多邻居新鲜/Stale/LLGR 混战优选、延迟 EoR 超时截断与重连部分撤回测试验证无残留黑洞。

## `grllgr` 包

根目录即为可导入包 `grllgr`，仅使用 Go 标准库：

```go
import grllgr "prescreen.local/ps-68c46bc6a3"

clock := grllgr.NewFakeClock(time.Unix(0, 0).UTC())
m := grllgr.NewManager(
    grllgr.WithClock(clock),
    grllgr.WithTimerDefaults(10*time.Second, time.Hour, 30*time.Second),
)

caps := grllgr.GROnlyCapabilities(10*time.Second, true, grllgr.IPv4Unicast())
caps = grllgr.WithLLGR(caps, grllgr.IPv4Unicast(), time.Hour)
_ = m.AddPeer(grllgr.PeerConfig{ID: "restarting-peer", Capabilities: caps})
_, _ = m.SessionUp("restarting-peer")
_ = m.UpsertRoute(grllgr.Path{ /* prefix, attributes, communities */ })

_, _ = m.SessionDown("restarting-peer", grllgr.DropEvent{
    Reason:          grllgr.DropTCPReset,
    ForwardingState: map[grllgr.Family]bool{grllgr.IPv4Unicast(): true},
})

clock.Advance(10 * time.Second)
_ = m.ProcessTimers() // GR RestartTimer 到期：NO_LLGR/无 LLGR 族清洗，其余提升 LLGR_STALE

_, _ = m.SessionUp("restarting-peer")
_ = m.EndOfRIB("restarting-peer", grllgr.IPv4Unicast()) // 立即对账并清扫未刷新路由
```

核心入口：

- `capability.go`：逐 AFI/SAFI 的 GR `F` 比特、LLGR 时间和 `NegotiateCapabilities`。
- `selector.go`：`ComparePaths`/`CompareRoutes` 先执行 RFC 9494 LLGR 最低优先门控，再比较 Weight、Local Pref、AS Path、Origin、MED、eBGP/iBGP、IGP metric 和稳定 tie-break。
- `rib.go`：并发安全的 `RIB`、前缀查询和 `Best`/`BestByPrefix`。
- `manager.go` 与 `session.go`：`SessionUp`/`SessionDown`、`UpsertRoute`、`WithdrawRoute`、`EndOfRIB`、`ProcessTimers`/`Advance`、EoR 与三个计时器的级联清扫。
- `community.go`：`LLGR_STALE = 0xFFFF0006`、`NO_LLGR = 0xFFFF0007` 及团体增删查。

验证：

```bash
gofmt -w *.go
go vet ./...
go test ./... -count=1
go test -race ./... -count=1
```

`grllgr_test.go` 覆盖多邻居 Fresh/GR-Stale/LLGR-Stale 混战、高 LocalPref 仍严格输给 LLGR 压降、`NO_LLGR` 阶段一清洗、LLGR 窗口到期、延迟 EoR 由 SelectionDeferral 截断、EoR 即时对账、重连部分撤回、逐地址族 `F`/LLGR 独立协商，以及重连后 LLGR 定时器继续运行的兜底路径。
