# RSVP-TE CSPF 与带宽预留引擎

零外部依赖的 Go 包，导入路径为 `prescreen.local/ps-4424c664cf`，包名为
`rsvpte`。它面向 MPLS RSVP-TE 控制面（RFC 3209 / RFC 4125），提供：

- 每链路 8 级 `UnreservedBandwidth[0..7]` 实时账本；
- Admin Group `include-any` / `include-all` / `exclude-any` 过滤；
- SRLG 风险分离（直接排除或与指定 LSP / Tunnel 分离）；
- 支持 IGP / TE 度量与最大跳数的 CSPF；
- 多跳全局试算、原子提交的抢占决策；
- 同一 `tunnel_id` 的 Shared Explicit（SE）Make-Before-Break（MBB）
  重优化、提交与回滚；
- 链路 Down 后的带宽回收与按优先级重路由。

## 关键语义

链路账本按 Holding Priority 维护 `Reserved[0..7]`，并派生：

```text
UnreservedBandwidth[p] = Capacity - sum(Reserved[h] for h <= p)
```

因此 `UnreservedBandwidth[0]` 最大、`[7]` 最小。新 LSP 的
`SetupPriority` 为 `s` 时，只有 `HoldingPriority > s` 的已建 LSP 可被抢占。

抢占按以下优先级选择精确的 LSP 集合：

1. 优先抢占 Holding Priority 最弱（数值最大）的 LSP；
2. 同优先级内最小化被抢占总带宽；
3. 再最小化被抢占 LSP 数量。

整个路径先完成 CSPF、逐跳容量试算和全局受害者集合选择，再统一执行抢占。
任一后续跳点失败都不会修改任何链路账本。

同一 `tunnel_id` 的多个 LSP 在重叠链路上按 `max(old_bw, new_bw)` 计入预留。
MBB 期间旧路径仍保留；只有 `Commit` 拆除旧路径后才释放旧独占链路带宽。
`Rollback` 会释放新路径，并恢复 MBB 期间被抢占的其他 LSP。
若链路故障影响未完成的 MBB 事务，引擎会先回滚该事务，再按故障流程处理
旧路径，避免悬挂事务。

链路故障时，受影响 LSP 先被回收整条旧路径的带宽，再按
`SetupPriority` 从高到低（`0` 优先）重路由。重路由本身仍可对更弱优先级的
其它 LSP 执行原子抢占。

## 快速开始

```go
package main

import (
	"fmt"

	rsvpte "prescreen.local/ps-4424c664cf"
)

func main() {
	e := rsvpte.NewEngine()
	_ = e.AddLink(rsvpte.Link{
		ID: "A-B", From: "A", To: "B",
		Capacity: 100, IGPMetric: 1,
	})
	_ = e.AddLink(rsvpte.Link{
		ID: "B-C", From: "B", To: "C",
		Capacity: 100, IGPMetric: 1,
	})

	res, err := e.Setup(rsvpte.SetupRequest{
		ID: "lsp-1", TunnelID: "tunnel-1",
		PathRequest: rsvpte.PathRequest{
			Source: "A", Destination: "C",
			Bandwidth:       40,
			SetupPriority:   rsvpte.Priority3,
			HoldingPriority: rsvpte.Priority3,
			Metric:          rsvpte.MetricIGP,
			AdminGroups: rsvpte.AdminGroupFilter{
				ExcludeAny: 0x1,
			},
		},
	})
	if err != nil {
		panic(err)
	}
	fmt.Println(res.Path.Links) // [A-B B-C]

	ledger, _ := e.Ledger("A-B")
	fmt.Println(ledger.UnreservedBandwidth[rsvpte.Priority3]) // 60
}
```

## 主要 API

- `Engine.Setup` / `Engine.Establish`：算路、抢占规划并原子建立 LSP。
- `Engine.ComputePath`：仅算路，不预留。
- `Engine.ComputeTunnelPath`：按 SE 共享语义为已有 Tunnel 预览新路径。
- `Engine.BeginMBB`：建立 MBB 事务，返回可 `Commit` / `Rollback` 的句柄。
- `Engine.Reoptimize`：`BeginMBB` + `Commit` 的便捷封装。
- `Engine.SetLinkDown` / `Engine.FailLink`：链路故障回收与级联重路由。
- `Engine.Ledger` / `Engine.Unreserved`：查询每链路预留账本。
- `Engine.Refresh` / `Engine.Validate`：软状态重算与内部一致性校验。

`PathRequest.MaxHops == 0` 表示不限制跳数；非零值为最大链路跳数。
`MetricTE` 在 `TEMetric == 0` 时回退到 `IGPMetric`。

## 测试

测试覆盖 8 级优先级矩阵、抢占优先级与最小带宽/数量选择、路径后段失败防误
抢占、跨多跳受害者只释放一次、SE 重叠链路 `max(old, new)`、MBB 提交/回滚、
Admin Group 过滤、SRLG 分离、度量/最大跳数以及链路故障级联重路由。

```bash
go test ./...
go test ./... -race
go vet ./...
```
