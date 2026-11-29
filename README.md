RFC 5340 定义的 OSPFv3 将拓扑信息与 IPv6 地址前缀彻底解耦：Router-LSA（0x2001）与 Network-LSA（0x2002）不再携带任何 IPv6 前缀，仅通过 Router-ID 与 Interface-ID 描述纯拓扑图；真正的可达 IPv6 前缀由独立的 Intra-Area-Prefix-LSA（0x2009）挂载到目标 Router-LSA 或 Network-LSA 上，并携带 `PrefixOptions`（`NU`/`LA`/`P` 位）与附加开销。实现 OSPFv3 区域内路由计算引擎时有三处极易出错：1）LSA 新旧比较与老化规则：按 RFC 2328/5340 顺序依次比较有符号 32 位序列号（从 `0x80000001` 到 `0x7FFFFFFF`，`0x80000000` 为保留非法值）、Fletcher 校验和与 `LS Age`（`MaxAge=3600` 优先于非 `MaxAge`，且两者差值大于 `MaxAgeDiff=900` 时较年轻者胜出）；2）双向邻接校验与多链路 ECMP：第一阶段 Dijkstra 仅对 Router/Network 顶点建树，必须严格校验双向链路存在（A 指向 B 且 B 反向指向 A，点到点多并行链路须按各自开销比较并保留全部等开销下一跳 ECMP）；3）第二阶段前缀挂载与过滤：仅将引用有效 SPF 树顶点的 Intra-Area-Prefix-LSA 挂载为路由条目，忽略设置了 `NU`（No Unicast）位的前缀，且当多个前缀 LSA 宣告同一 IPv6 前缀时选择总开销最小者并合并等开销下一跳。为路由器控制面交付可导入的零外部依赖 Go OSPFv3 LSDB 与两阶段 SPF 计算包。规则：1）实现完整 LSDB 管理（支持 0x2001/0x2002/0x2009 LSA 原始头解析、RFC 严格新旧比较、`MaxAge=3600` 刷除与 `MaxAgeDiff=900` 判定）；2）实现第一阶段拓扑 SPF（严格双向连通性校验、Transit Network 虚拟节点零出边开销、ECMP 多下一跳集合收集与 Stub/断连节点排除）；3）实现第二阶段 IPv6 前缀计算（支持 `NU` 位过滤、`LA` 本地地址零开销语义、前缀聚合与多源同前缀 ECMP 合并）；4）提供单元测试覆盖序列号临界回绕比较、`MaxAge`/`MaxAgeDiff` 边界、单向残链忽略、Transit 广播网与点到点多链路 ECMP 以及 `NU` 位过滤。

## Implementation

The module root is an importable `ospfv3` package with no dependencies
outside the Go standard library:

- `LSDB` stores LSAs by `(LS type, Link State ID, Advertising Router)` and
  installs them using RFC 2328 section 13.1 ordering. `CompareLSA` implements
  signed sequence number, Fletcher checksum, `MaxAge` and `MaxAgeDiff`
  comparison. `Age` flushes LSAs at `MaxAge`; `AdvanceAge` retains MaxAge
  entries and `PurgeMaxAge` removes them.
- `ParseLSA` and the typed `RouterBody`, `NetworkBody` and
  `IntraAreaPrefixBody` accessors decode the OSPFv3 wire format. Builders
  compute the Fletcher checksum; `ChecksumValid` verifies it.
- `ComputeSPF` performs the topology-only Dijkstra pass. Router/network links
  require reverse advertisement, transit network outgoing edges cost zero,
  and every equal-cost first hop is retained in `SPFVertex.NextHops`.
- `ComputeRoutes` (or `SPFTree.Routes`) performs the prefix pass. It skips
  `NU` prefixes, applies zero metric to `LA` prefixes, ignores references to
  vertices outside the tree, and merges equal-cost sources for duplicate
  prefixes.

Run the test suite with:

```sh
go test ./...
```
