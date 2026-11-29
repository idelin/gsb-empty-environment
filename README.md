# Cilium 风格安全身份与策略编译引擎

零外部依赖的 Go 包：把标签集合映射为 24 位安全身份，把
`CiliumNetworkPolicy` 编译成每个端点紧凑的
`(Identity, Protocol, PortRange) -> Allow|Deny` 查表，并以单调
`PolicyRevision` 原子发布。

模块路径：`prescreen.local/ps-bc57ade4df`，包名：`cilium`。

## 能力

- `IdentityAllocator`：标签集合到唯一 24 位身份的分配、引用计数与回收。
- `CIDRMinusExcept`：IPv4/IPv6 `CIDR minus except` 最简不相交前缀拆解。
- `IPCache`：IPv4/IPv6 最长前缀匹配（LPM）身份查询。
- `Engine`：标签选择器、Ingress/Egress 独立默认拒绝、Allow/Deny 绝对优先级、
  L3 通配、L4 协议/端口/端口范围裁剪。
- `Engine.Evaluate`：从源端点评估 Egress；`EvaluateIngress` 评估到目标端点的
  Ingress。
- 增量编译：策略变更只重算被旧版本或新版本策略选中的端点；其余端点复用已有
  不可变映射。
- 原子发布：新快照完整构建后才执行原子指针切换，编译期间旧 revision 继续生效。

## 快速开始

```go
package main

import (
	"fmt"
	"net"

	cilium "prescreen.local/ps-bc57ade4df"
)

func main() {
	engine := cilium.NewEngine()

	server, _ := engine.AddEndpoint("server", cilium.NewLabelSet("app=server"), net.ParseIP("10.0.0.10"))
	client, _ := engine.AddEndpoint("client", cilium.NewLabelSet("app=client"), net.ParseIP("10.0.0.20"))

	_, err := engine.UpsertPolicy(&cilium.CiliumNetworkPolicy{
		Name:             "web",
		EndpointSelector: cilium.Selector(map[string]string{"app": "server"}),
		Ingress: []cilium.IngressRule{
			{
				From:    []cilium.Peer{cilium.EndpointPeer(cilium.Selector(map[string]string{"app": "client"}))},
				ToPorts: []cilium.PortRule{cilium.NewPortRule(cilium.ProtocolTCP, cilium.PortRange{Start: 8000, End: 9000})},
				Action:  cilium.ActionAllow,
			},
			{
				From:    []cilium.Peer{cilium.EndpointPeer(cilium.Selector(map[string]string{"app": "client"}))},
				ToPorts: []cilium.PortRule{cilium.NewPortRule(cilium.ProtocolTCP, cilium.PortRange{Start: 8080, End: 8090})},
				Action:  cilium.ActionDeny,
			},
		},
	})
	if err != nil {
		panic(err)
	}

	fmt.Println(engine.EvaluateIngress(server, client.IPs[0], cilium.ProtocolTCP, 8000).Verdict) // allow
	fmt.Println(engine.EvaluateIngress(server, client.IPs[0], cilium.ProtocolTCP, 8080).Verdict) // deny
	fmt.Println(engine.Revision())                                                               // 当前已发布版本
}
```

## 语义约定

- 同一标签集合始终映射到同一身份；不同标签集合得到不同身份。可分配范围为
  `0x000100` 到 `0xFFFFFF`，`0` 保留为策略表中的 L3 通配身份。
- 策略方向字段为 `nil` 表示未声明该方向，保持默认放行；字段为非 nil（包括空
  slice）即为该方向激活默认拒绝，且两个方向完全独立。
- `Action` 零值为 `ActionAllow`。
- 规则 `From`/`To` 为空表示 L3 通配；显式的空选择器也表示通配。
- `ToPorts` 为空表示所有协议、所有端口；`PortRange{0, 0}` 或 `AllPorts` 表示
  全端口通配。
- 编译时先合并 Allow 与 Deny，再从 Allow 区间中精确减去 Deny 区间；Deny 区间
  本身保留在映射中。查询时仍按“先 Deny、后 Allow、最后默认动作”执行，因此
  L3/协议通配 Deny 可以覆盖更具体的 Allow。
- CIDR 的每个除外网段先做精确前缀减法，再为每个剩余前缀分配独立 CIDR 身份并
  写入 IPCache。被排除 IP 不会命中父网段身份。
- `Evaluate` 返回 `Decision`，其中包含 verdict、revision、是否命中显式规则、
  对端身份和默认拒绝状态。未知源/目标端点按拒绝处理（fail closed）。
- 每次成功发布的新快照（端点注册、策略增删改）都会递增 `PolicyRevision`；
  发布失败或校验失败不会递增。

## 关键 API

| API | 说明 |
| --- | --- |
| `NewIdentityAllocator`, `Allocate`, `Ensure`, `Release` | 身份分配与回收 |
| `CIDRMinusExcept`, `CIDRMinusExceptStrings` | CIDR 减法 |
| `NewIPCache`, `Insert`, `Lookup`, `Clone` | IPCache LPM |
| `NewEngine`, `AddEndpoint`, `UpsertPolicy`, `ReplacePolicies` | 控制平面写入 |
| `Evaluate`, `EvaluateIngress`, `EndpointPolicy` | 数据面评估/查表 |
| `PolicyMap.Lookup`, `PolicyMap.Table`, `PolicyMap.Entries` | 紧凑策略表访问 |

## 测试

```bash
go test ./...
go test -race ./...
go vet ./...
```

测试覆盖单方向默认拒绝隔离、端口范围 Allow/Deny 交错裁剪、通配端口 Deny、
多重 CIDR `except`（IPv4/IPv6）、IPCache LPM、身份回收，以及阻塞编译期间的
旧 revision 原子生效。
