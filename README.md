裸金属云与虚拟化宿主机在将 PCIe SR-IOV Virtual Functions（VF）直通（VFIO）给不同租户虚拟机前，需要一套可嵌入 VMM 调度器的无外部依赖 C++17 PCIe 拓扑与配置空间安全审计组件。

本组件直接解析 PCIe 设备 256 字节标准配置头和 4KB 扩展配置空间原始字节，并沿总线拓扑检查 ACS、ATS 与 SR-IOV 隔离边界，用于阻断同一 Switch 下恶意 VF 通过点对点（P2P）DMA 绕过 IOMMU、访问相邻租户内存或滥用 ATS 伪造已翻译地址。

## 功能

- 解析标准配置头、legacy capability 链表，以及 `0x100` 起 4KB 空间内的 Extended Capability 链表。
- 对 capability 偏移、dword 对齐、4KB 边界与链表环路做严格校验；畸形配置直接判为不可信。
- 提取 PCIe Capability、ACS（`0x000D`）、ARI（`0x000E`）、ATS（`0x000F`）与 SR-IOV（`0x0010`）寄存器字段。
- 沿任意两个 BDF 的父链向上回溯至 Root Port，逐跳审计 Switch 下行端口与多功能设备。
- 强制要求 ACS 的 `V/B/R/C/U` 位同时被硬件支持和控制寄存器启用；启用 `T`（Direct Translated P2P）或缺少任一位时合并隔离组并报错。
- 对支持 ATS 的设备，要求其直接上游端口启用 ACS `B`（Translation Blocking），并可单独审计 `AT=10b` 已翻译请求。
- 校验 SR-IOV `InitialVFs/NumVFs <= TotalVFs`，按 `FirstVFOffset + n * VFStride` 生成 VF BDF，检测溢出、重复以及与现有拓扑设备的冲突。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标 `pcie_audit` 使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译，无第三方依赖。

## 使用概览

```cpp
#include "pcie_audit/pcie_audit.hpp"

using namespace pcie_audit;

Topology topology;
topology.add_device({0, 0, 0}, ConfigSpace(root_port_bytes));
topology.add_device({1, 0, 0}, ConfigSpace(downstream_port_bytes), Bdf{0, 0, 0});
topology.add_device({2, 0, 0}, ConfigSpace(vf_endpoint_bytes), Bdf{1, 0, 0});
topology.add_device({3, 0, 0}, ConfigSpace(other_endpoint_bytes), Bdf{1, 0, 0});

IsolationAuditor auditor(topology);
AuditReport report = auditor.audit_pair(Bdf{2, 0, 0}, Bdf{3, 0, 0});

if (!report.passed()) {
    for (const Violation& violation : report.violations) {
        // violation.code / violation.subject / violation.port / violation.missing_acs_bits
    }
}
```

`ConfigSpace` 接受任意至少 256 字节的输入，最多解析前 4096 字节。扩展 capability 的 `Next Capability Offset` 为 0 时链表结束；任何非对齐、越界或重复偏移都会通过 `ConfigSpace::error()` 返回，并使 `ConfigSpace::valid()` 为 `false`。

## 审计策略

- Switch 下行端口和多功能设备必须同时支持并启用 `V/B/R/C/U`。
- Root Port 若声明 ACS，则同样要求完整控制位；未声明 ACS 时，ATS 设备的 `B` 检查仍会强制要求其上游端口提供 Translation Blocking。
- 任何路径设备启用 `T` 都会使两个租户设备进入同一不可拆分组。
- 多功能设备只有在其 ACS 控制完整的条件下才允许按 function 分属不同租户；否则强制合并。
- 已翻译请求（ATS `AT=10b`）必须由直接上游端口的 ACS `B` 拦截，否则报告 `ATS_TRANSLATION_BLOCKING_DISABLED`。

## 测试覆盖

`tests/test_pcie_audit.cpp` 覆盖：

- 全路径 ACS 完整启用的隔离通过场景；
- 单个 Switch 下行端口缺少 `P2P Request Redirect (R)` 的跨租户 P2P 逃逸拦截；
- 多功能设备未启用 ACS 的伪隔离拦截；
- ATS 设备上游缺少 Translation Blocking 的 `AT=10b` 绕过拦截；
- ACS Direct Translated P2P（`T`）启用拦截；
- 自环与双节点循环 Extended Capability 链表拒绝；
- SR-IOV `NumVFs > TotalVFs` 与 VF BDF 冲突检测。
