面向高性能计算与 AI 节点的 Kubelet 在同时分配独占 CPU 核心、大页内存与 PCIe 设备（GPU/NIC）时，若各资源管理器各自为政会导致跨 NUMA 节点内存访问性能暴跌，因此需要 Topology Manager 在不同策略（`best-effort`、`restricted`、`single-numa-node`）下求取多资源提供商的全局最优 NUMA 亲和掩码。请为节点资源管理代理实现可导入的 Go Topology Manager 与多资源亲和协调包（仅用标准库）。包需汇总多个 Hint Provider（CPU、Memory、多类 PCIe Device）上报的拓扑提示列表（`NUMANodeAffinity` 位掩码与 `Preferred` 标志），按容器级（`container`）或 Pod 级（`pod`）作用域计算所有合法掩码组合的并集并筛选出覆盖最少 NUMA 节点数的最优 `Preferred` 掩码；严格执行 `none`/`best-effort`/`restricted`/`single-numa-node` 四种准入策略（在 `restricted` 下拒绝非 Preferred 组合，在 `single-numa-node` 下拒绝跨越多个 NUMA 节点的分配），并支持 InitContainer 资源复用与容器退出后的独占位掩码原子归还。通过 4-NUMA 节点异构拓扑、资源碎片化与 Pod/Container 双作用域测试验证最优亲和选择与准入拒绝准确。

## 实现

`topologymanager/` 是仅依赖 Go 标准库的可导入包：

- `Hint` 包含 `NUMANodeAffinity Mask` 与 `Preferred bool`，`ProviderHints` 表示 CPU、Memory、HugePages、GPU、NIC 等一个 Provider 的完整提示列表。
- `Coordinator.EnumerateCandidates` 枚举所有 Provider 提示的笛卡尔积；每个组合使用按位与 `Mask.Intersect` 合并 NUMA 掩码，组合的 `Preferred` 为所有选中提示的逻辑与，且零掩码不是 Preferred。
- 候选按“非零兼容 → NUMA 节点数最少 → Preferred 优先 → 掩码数值/枚举顺序稳定”排序；`Decision.OptimalPreferred` 专门返回覆盖节点最少的 Preferred 组合。
- 策略裁决：`none` 仅给建议且始终准入；`best-effort` 选择最窄候选并允许非 Preferred/多节点；`restricted` 只接受存在 Preferred 组合的最优 Preferred 掩码；`single-numa-node` 只接受 `Count()==1` 的组合。
- `TopologyManager` 组合 `Coordinator` 与 `Inventory`；`Inventory.Reserve` 在同一把锁内先完整计算 CPU、内存、大页和 PCIe 选择，再原子提交；`ReleaseContainer`/`Lease.Release` 原子归还全部独占资源，`TransferLease` 支持 InitContainer 到 App 的租约移交。
- `Inventory.CPUHints`、`MemoryHints`、`HugePageHints`、`PCIeHints` 和 `ProviderHintsForRequest` 可从当前碎片化台账生成参考提示。

导入路径：

```go
import topo "prescreen.local/ps-261c1018dc/topologymanager"
```

最小调用：

```go
manager, err := topo.NewTopologyManager(topo.PolicyRestricted, topo.ScopeContainer, topology)
if err != nil {
    panic(err)
}
decision, err := manager.EvaluateContainer(topo.ContainerRequest{
    ID:            "trainer-0",
    ProviderHints: providerHints,
})
if err != nil {
    panic(err)
}
if !decision.Admitted {
    // decision.Rejection 包含策略、原因和候选统计。
    panic(decision.Reason)
}

lease, decision, err := manager.AllocateContainer(topo.ContainerRequest{
    ID:            "trainer-0",
    ProviderHints: providerHints,
    Resources:     &topo.ResourceRequest{CPUCores: 4, PCIDevices: []topo.DeviceRequest{{Class: topo.ResourceGPU, Count: 1}}},
})
if err != nil {
    panic(err)
}
defer lease.Release()
_ = decision.Affinity
```

Pod 作用域把多个容器的 `ProviderHints` 通过 `FlattenContainerHints` 命名空间化后放入同一个笛卡尔积，因此 Pod 内 CPU、内存和多类 PCIe 资源会求取统一亲和域。

验证：

```bash
go test ./... -count=1
go test -race ./... -count=1
go vet ./...
```

测试覆盖 4-NUMA 异构拓扑（Node 3 无 GPU、Node 2 独有 1 GiB 大页）、碎片化后亲和从 Node 0 迁移到 Node 1、Container/Pod 双作用域、16 个策略裁决子用例、InitContainer 释放后精确复用 CPU/GPU、租约移交以及 6 容器并发预留/释放。
