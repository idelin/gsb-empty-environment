# EVPN/VXLAN Control Plane

`evpn` is a zero-external-dependency Go package for a BGP EVPN (RFC 7432 /
RFC 9136) VXLAN control plane. It parses EVPN routes, maintains a multi-VTEP
RIB, arbitrates MAC ownership across VTEPs and Ethernet Segments, elects
Designated Forwarders, and compiles per-VTEP forwarding tables.

Module: `prescreen.local/ps-307f190600` (package name `evpn`)

## Features

- Route types 1, 2, 3, and 5: NLRI encode/decode, plus BGP UPDATE and
  extended-community parsing.
- Type 2 `ESI`, `EthTag`, `MAC`, optional IP, VNI, and `MAC Mobility`
  (`Sticky`, `Seq`) handling.
- Type 1 per-ES / per-EVI A-D routes and `0xffffffff` mass-withdraw markers.
- MAC mobility arbitration:
  - Sticky always wins over non-sticky; two sticky owners raise a conflict
    event.
  - Cross-ESI moves use the highest sequence, then the lowest sender IP.
  - Same non-zero ESI partners stay all-active and never bump the sequence.
  - Superseded cross-ESI paths are withdrawn from the RIB.
- Duplicate-MAC detection and sliding-window flapping protection. More than
  `N` cross-VTEP migrations in `M` seconds freezes the MAC, removes it from
  all FDBs, and suppresses its advertisements.
- Per-VLAN DF election with HRW (rendezvous hashing) or traditional modulo.
  Withdrawing a type-1 per-ES route atomically mass-withdraws all MAC paths
  for that ESI and fails over to surviving all-active partners.
- Per-VTEP forwarding compilation:
  - L2 FDB with all-active ECMP next-hop lists.
  - BUM replication table excluding the local VTEP, same-ES split-horizon
    paths, and non-DF redundant paths.
  - Symmetric IRB table from type-5 routes, including per-next-hop L3 VNI.

## Quick Start

```go
package main

import (
	"fmt"
	"net/netip"
	"time"

	evpn "prescreen.local/ps-307f190600"
)

func main() {
	cp := evpn.NewControlPlane(evpn.Config{
		MigrationWindow: 10 * time.Second,
		MaxMigrations:   3,
		DFAlgorithm:     evpn.DFAlgorithmHRW,
	})

	a := netip.MustParseAddr("10.0.0.1")
	b := netip.MustParseAddr("10.0.0.2")
	esi := evpn.MustParseESI("100")
	mac := evpn.MustParseMAC("02:00:00:00:00:01")

	// Both VTEPs are attached to the same all-active Ethernet Segment.
	cp.AddRoute(evpn.NewADRoute(a, esi, 0, 5001))
	cp.AddRoute(evpn.NewADRoute(b, esi, 0, 5001))

	// The VM is learned on A and synchronized to B without a sequence bump.
	cp.LearnLocal(evpn.Route{Type: evpn.Type2, Origin: a, EthTag: 100, MAC: mac, ESI: esi, VNI: 5001})
	cp.LearnLocal(evpn.Route{Type: evpn.Type2, Origin: b, EthTag: 100, MAC: mac, ESI: esi, VNI: 5001})

	state := cp.CompileVTEP(netip.MustParseAddr("10.0.0.3"))
	fmt.Println(state.FDB)

	// A single type-1 withdrawal triggers the ESI mass withdraw and failover.
	cp.WithdrawRoute(evpn.NewADRoute(a, esi, 0, 5001))
}
```

`NewMACRoute`, `NewIMETRoute`, and `NewIPPrefixRoute` provide shorthand
constructors. `Advertise` accepts fully specified routes (including an
explicit `MACMobility`), while `LearnLocal` derives the sequence number for
local learning.

## Semantics

- A MAC freezes only when the migration count is **strictly greater than**
  `MaxMigrations` inside `MigrationWindow`.
- Same-ESI synchronization is identified by a non-zero ESI match. It keeps
  both VTEPs as active ECMP paths.
- Sticky conflict is reported through `Warnings()` as a `sticky-conflict`
  event; the highest sequence / lowest sender IP chooses a deterministic
  winner.
- HRW weight is a stable FNV-1a hash over `(ESI, Ethernet Tag, PE IP)`.
  Modulo uses the IP-sorted candidate list and `vlan % len(candidates)`.
- All control-plane mutations are serialized; forwarding state is derived
  atomically, so a mass withdraw cannot expose a partially updated FDB.

## Wire Helpers

```go
routes, err := evpn.ParseNLRI(nlriBytes)
encoded, err := evpn.MarshalNLRI(routes[0])
update, err := evpn.ParseBGPUpdate(bgpMessage)
msg, err := evpn.MarshalBGPUpdate(nextHop, routes, withdrawals)
```

`ParseBGPUpdateFrom(message, peer)` also populates the origin of withdrawals,
which do not carry a next hop in EVPN NLRI.

## File Layout

- `types.go`: MAC/ESI/RD/mobility primitives.
- `route.go`: unified route model and constructors.
- `wire.go`: NLRI, extended-community, and BGP UPDATE codecs.
- `controlplane.go`: RIB, arbitration, mass withdraw, flapping control.
- `df.go`: HRW / modulo DF election.
- `forwarding.go`: FDB, BUM, and IRB compilation.
- `evpn_test.go`: acceptance tests for every scenario above.

Run:

```sh
go test ./...
go test -race ./...
go vet ./...
```

## 中文说明

本包为零外部依赖的 Go BGP EVPN 控制面与转发面编译库，覆盖：

- Type 1/2/3/5 路由的完整编解码与 BGP UPDATE / MAC Mobility 扩展团体解析；
- 同一非零 ESI 的双活伙伴同步（不递增 seq）与多台 all-active ECMP；
- 跨 ESI 迁移按最大 seq、相同 seq 按较低发送者 IP 决胜，旧路径自动撤销；
- Sticky MAC 防劫持及双 Sticky 冲突告警；
- 窗口 M 秒内迁移次数超过 N 次后冻结 MAC、从 FDB 删除并停止通告；
- HRW 与传统 Mod 每 VLAN DF 选举，Type 1 per-ES 撤销时 ESI 级 Mass
  Withdraw 并瞬时切换到存活伙伴；
- 每个 VTEP 的 L2 FDB、BUM 复制表（排除本机、同 ES 水平分割及非 DF 冗余
  路径）、对称 IRB 三层路由表。

