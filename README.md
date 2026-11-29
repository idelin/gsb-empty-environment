# RFC 8415 DHCPv6 Lease and Prefix-Pool Engine

`dhcpv6` 是一个零外部依赖、可直接导入的 Go 包，面向 BNG/接入网关控制面，
同时管理主机地址租约（`IA_NA`）与委派前缀租约（`IA_PD`）。

## 能力

- 原始 DHCPv6 消息与选项编解码：`ClientID`、`ServerID`、`IA_NA`、`IA_PD`、
  `IAAddr`、`IAPrefix`、`StatusCode`、`RapidCommit`。
- 多长度 IPv6 前缀树：同一父池内可按请求切分 `/56`、`/60`、`/64` 等长度，
  分配结果互不重叠；释放或过期后递归合并空闲 buddy prefix。
- 地址池：顺序分配、精确分配、预留、过期回收、`Decline` 隔离队列。
- 有状态服务端：`Solicit`、`Request`、`Renew`、`Rebind`、`Release`、
  `Decline`、`Confirm`，以 `(DUID, IAID)` 绑定租约容器。
- 严格校验 `Server Identifier`，支持 `Rapid Commit` 原子提交。
- 强制生命周期不变量 `preferred_lifetime <= valid_lifetime` 与
  `T1 < T2 <= preferred_lifetime`。
- 续租时发现地址/前缀已离开当前链路或池，返回 `preferred=0, valid=0`。
- `Confirm` 只检查链路归属，不修改任何租约计时器。

## 快速开始

```go
package main

import (
	"net/netip"

	"prescreen.local/ps-cf73307a7e"
)

func main() {
	server, err := dhcpv6.NewServer(dhcpv6.ServerConfig{
		ServerDUID:        []byte{0, 2, 0, 1, 0xde, 0xad, 0xbe, 0xef},
		RapidCommit:       true,
		PreferredLifetime: 3600,
		ValidLifetime:     7200,
		T1:                1800,
		T2:                2700,
		AddressPools: []dhcpv6.AddressPoolConfig{{
			Name:   "hosts",
			Prefix: netip.MustParsePrefix("2001:db8:1::/64"),
		}},
		PrefixPools: []dhcpv6.PrefixPoolConfig{{
			Name:   "pd",
			Prefix: netip.MustParsePrefix("2001:db8:abcd::/48"),
		}},
		LinkPrefixes: []netip.Prefix{
			netip.MustParsePrefix("2001:db8:1::/64"),
		},
	})
	if err != nil {
		panic(err)
	}

	reply, err := server.HandleMessage(rawDHCPv6Packet)
	if err != nil {
		// 协议非法或 Server Identifier 不匹配时丢弃报文。
		return
	}
	rawReply, err := reply.MarshalBinary()
	_ = rawReply
	_ = err
}
```

报文层也可以单独使用：

```go
message, err := dhcpv6.ParseMessage(packet)
if err != nil {
	return
}
clientID, ok := message.ClientID()
if ok {
	// clientID 是 DUID 原始字节。
}
```

前缀池单独使用时：

```go
pool, _ := dhcpv6.NewPrefixPool("pd", netip.MustParsePrefix("2001:db8:abcd::/48"))
prefix, _ := pool.Allocate(56, "customer-42")
allocated, _ := pool.Allocate(60, "customer-43")

// 释放后会与相邻空闲 buddy 自动合并。
pool.Release(prefix)
pool.Release(allocated)
```

## 关键语义

- `Solicit` 中的 Offer 资源先进入池预留；`Request` 用匹配的
  `Server Identifier` 将预留原子转成租约。
- `Solicit` 携带 `RapidCommit` 且服务端启用该能力时，直接返回 `Reply`，
  同时提交 `IA_NA`/`IA_PD` 租约。
- `Renew`/`Rebind` 对有效租约刷新 `UpdatedAt`、`ExpiresAt` 与池侧过期时间；
  对跨链路地址或已移除池中的资源返回零寿命并释放绑定。
- `Decline` 将地址移入隔离队列，隔离期内不会被分配；隔离到期后自动回收。
- `Confirm` 只读取当前 `LinkPrefixes`（未配置时回退到地址池前缀），
  地址缺失或跨链路返回 `NotOnLink`，不会刷新 T1/T2 或租约到期时间。

## 验证

```bash
go test ./...
go test -race ./...
go vet ./...
```

测试覆盖变长前缀切分与 buddy 合并、地址隔离与过期回收、四阶段交互、
Server Identifier 校验、Rapid Commit、Renew/Rebind 零寿命降级、
Decline 隔离以及 Confirm 不改租期。
