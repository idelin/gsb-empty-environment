企业级路由守护进程在实现 OSPFv2（`RFC 2328`）链路状态数据库（LSDB）与最短路径优先（SPF）路由计算时，必须在多区域（Backbone Area 0 + 普通区域）拓扑上同时处理 32 位有符号 LSA 序列号新鲜度比较、3600 秒 `MaxAge` 老化驱逐、双向链接对称性校验（Router-LSA 与 Network-LSA 双向互指才算有效边）以及严格按「域内（Intra-Area）> 域间（Inter-Area）> 外部 Type-1 > 外部 Type-2」优先级的等价多路径（ECMP）路由表合成。为路由协议引擎交付零外部依赖 Go 可导入包。要求：1）实现 LSDB 管理器与 RFC 2328 §13.1 LSA 新鲜度比较器：支持 Type 1（Router）、Type 2（Network）、Type 3（Summary）、Type 4（ASBR Summary）与 Type 5（AS-External）LSA，按「序列号更大（线性范围 `0x80000001..0x7FFFFFFF`）> Fletcher 校验和更大 > `Age == MaxAge(3600)` 优先 > `|Age1 - Age2| > MaxAgeDiff(900)` 时更年轻者胜」精确判定更新、相同或陈旧；2）实现虚拟时钟驱动的 LSA 老化与 `MaxAge` 洪泛撤回（排除已老化 `Age == 3600` 的 LSA 参与 SPF 计算）；3）实现完整的 RFC 2328 §16 两阶段 Dijkstra SPF 与 ECMP 下一跳继承：第一阶段对每个区域计算域内有向图（严格校验点到点与中转网段 `Transit` 的双向链接对称性——单向宣称必须忽略），并保留所有总开销相同的 ECMP 下一跳集合；第二阶段结合 Area 0 的 Type 3 Summary-LSA 与 Type 4/5 External-LSA 计算域间与外部路由（准确处理非零 `Forwarding Address` 递归解析、Type-1 总开销与 Type-2 的 `(ExternalCost, InternalCost)` 二元组比较及同前缀四级优先级覆盖规则）；4）支持按指定本地 RouterID 与多区域拓扑生成完整确定性转发表（RIB）。单元测试须覆盖单向链路忽略、MaxAge 撤回、`MaxAgeDiff` 边界、Type-1/Type-2 外部路由决胜与多路径 ECMP 下一跳计算。

## OSPFv2 LSDB / SPF package (`ospf`)

Zero third-party dependency, importable Go package implementing RFC 2328
link-state database management and two-phase SPF route calculation.

### Layout

- `ospf/types.go` — RouterID/AreaID/IPv4, LSA headers and Type 1-5 payloads.
- `ospf/freshness.go` — RFC 2328 §13.1 comparator and Fletcher checksum.
- `ospf/lsdb.go` — per-area LSDB, virtual clock, aging and MaxAge flush.
- `ospf/topology.go` — multi-area topology and bidirectional graph builder.
- `ospf/spf.go` — RFC 2328 §16.1 Dijkstra with ECMP next-hop inheritance.
- `ospf/rib.go` — inter-area/Type 4-5 external synthesis and four-level RIB.

### Key behaviors

- Freshness order: signed sequence `0x80000001..0x7FFFFFFF`, then checksum,
  then `MaxAge` preference, then `MaxAgeDiff(900)` age comparison.
- Aged LSAs (`Age == 3600`) stay stored as withdrawn but never enter SPF.
- Point-to-point and transit adjacencies are admitted only when confirmed in
  both directions; one-way claims are ignored.
- External routes support non-zero forwarding-address recursion, E1 total
  metrics and E2 `(ExternalCost, InternalCost)` tuple tie-breaking.
- Same-prefix preference is strictly
  intra-area > inter-area > external Type-1 > external Type-2, and RIB output
  (route and next-hop ordering) is deterministic.

### Tests

`go test ./...` covers unidirectional-link suppression, MaxAge withdrawal,
the MaxAgeDiff boundary, E1/E2 decisions and multi-path ECMP next hops.
