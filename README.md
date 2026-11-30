# PCIe ACS / IOMMU 隔离核验库

面向多租户裸金属与虚拟化宿主设备分配器的 C++17 静态核验库。库直接接收
每个 Root Port、Switch Upstream/Downstream Port、PF/VF 的 4096 字节 PCIe
配置空间快照，解析能力链与拓扑，输出 ACS、ATS、ARI、SR-IOV 风险以及每个
直通 Endpoint 的最小 IOMMU 隔离组。

## 依赖与构建

- C++17，无第三方运行时或构建依赖。
- 库源码只使用 C++ 标准库。
- 公开头文件：`include/pci_acs.h`、`include/pci_acs/pci_acs.hpp`。
- 库目标：`pci_acs` / `pci_acs::pci_acs`。

```sh
cmake -S . -B build \
  -DCMAKE_CXX_COMPILER=/path/to/clang++ \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

CMake 对库和测试统一启用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## 快速使用

```cpp
#include "pci_acs.h"

pci_acs::ConfigBytes rootPortConfig{};
pci_acs::ConfigBytes switchConfig{};
pci_acs::ConfigBytes endpointConfig{};

pci_acs::Bdf rootPortBdf{0, 1, 0};
pci_acs::Bdf switchBdf{1, 0, 0};
pci_acs::Bdf endpointBdf{2, 0, 0};

pci_acs::Topology topology;

pci_acs::DeviceNode rootPort(rootPortBdf, rootPortConfig);
topology.addDevice(rootPort);

pci_acs::DeviceNode upstream(switchBdf, switchConfig);
upstream.upstream = rootPortBdf;
topology.addDevice(upstream);

pci_acs::DeviceNode endpoint(endpointBdf, endpointConfig);
endpoint.upstream = switchBdf;
endpoint.tenant = 7;
endpoint.barSizeHints.push_back(pci_acs::BarSizeHint{0, 1U << 20U});
topology.addDevice(endpoint);

const pci_acs::VerificationReport report =
    pci_acs::verifyTopology(topology);

if (!report.ok()) {
    for (const pci_acs::Finding& finding : report.findings) {
        // finding.path 从目标设备开始，逐级指向 Root Port/Root Complex。
        // finding.component 是实际失败的 Switch Port 或上游组件。
    }
}
```

`Topology` 使用显式 `upstream` 关系描述设备树，不依赖总线号猜测父节点。顶层
设备可以是 Root Port，也可以显式加入 `DeviceRole::RootComplex` 节点。

## 解析内容

`parseConfig()` 解析并严格校验：

- 标准 256 字节头：Vendor/Device/Class/Header Type、Primary/Secondary/
  Subordinate Bus、Command/Status、BAR。
- Type 0 的 6 个 BAR；Type 1 的 2 个 BAR、I/O 与 32/64 位内存窗口。
- Legacy Capability 链（`0x34` 指针，结构位于 `0x40..0xfc`）。
- PCIe Extended Capability 链（`0x100..0xffc`）。
- PCIe Capability、ACS `0x000d`、ARI `0x000e`、ATS `0x000f`、
  SR-IOV `0x0010`。

能力链防御包括：

- 指针未按 4 字节对齐；
- 指针落在合法窗口之外；
- 指针回指已访问节点形成的环；
- 表项数量超过安全上限；
- Extended Capability 位于 `0xffc` 但寄存器已越过 4096 字节。

任一解析问题都会转换为 `Finding`，并默认使报告 `secure == false`。

### BAR 尺寸

4096 字节配置快照只能给出 BAR 当前基址和类型；标准 BAR 尺寸需要写全 1 后
读回掩码，不能从单次快照推导。调用方可从分配器或枚举流程传入
`BarSizeHint`：

```cpp
endpoint.barSizeHints = {
    pci_acs::BarSizeHint{0, 16U * 1024U * 1024U},
    pci_acs::BarSizeHint{2, 64U * 1024U * 1024U},
};
```

未提供提示时 `BarWindow::size_known == false`。跨租户 BAR 重叠检查只有在双方
尺寸已知时才做完整区间比较；否则只比较完全相同的非零基址。

## 安全判定

对每个 `passthrough && dmaCapable` 的 Endpoint，库沿
`Endpoint -> ... -> Root Port/Root Complex` 检查：

1. 所有 Root Port、Switch Upstream/Downstream Port、Bridge 以及非
   Endpoint 的多功能上游组件必须具备 ACS，且
   `V/B/R/C/U` 五位同时出现在 ACS Capability 与 ACS Control 中。
2. 未受信任且启用 ATS 的 Endpoint，其所有上游 Switch Port 必须启用
   Translation Blocking，且不得启用 ACS Direct Translated P2P。
3. 启用 SR-IOV VF 的 PF 必须设置 ARI Capable Hierarchy，且路径上存在启用
   ARI Forwarding 的端口；显式 VF 还必须指向拓扑中的 PF。
4. 同槽多功能函数在缺少 ARI 隔离时禁止分配给不同租户；共享 ACS 缺陷域的
   不同租户 Endpoint 会生成跨租户 P2P 证据。
5. 启用 ATS、路径未阻断且 BAR 窗口与相邻租户重叠时，生成
   `AtsAdjacentTenantBarExposure`。

可通过 `VerificationOptions` 关闭特定策略，但安全默认值全部开启。平台可信
ATS 设备可设置 `DeviceNode::trustedAts = true`，跳过 ATS 未受信任路径规则。

## IOMMU 分组

`VerificationReport::iommuGroups` 给出当前 ACS 模型下的最小强制合并组：

- 路径上每级组件都具备完整 `V/B/R/C/U` 时，Endpoint 独立成组。
- 某上游组件缺少任一 ACS 位或整项 ACS 时，以该组件的父 Switch/Root Port
  域为锚点，合并该域下所有受影响 Endpoint。
- 没有 ARI 隔离的同槽多功能函数强制合并。
- 组号从 1 开始，按组内最小 BDF 稳定排序；`groupOf()` 可直接查询设备组号。
- `IommuGroup::anchor` 标识导致合并的公共上游锚点，`reason` 说明分组原因。

该结果表达的是“设备分配器必须视为同一 DMA 隔离域”的最小集合，不替代实际
IOMMU 硬件能力探测。

## 报告结构

```cpp
struct VerificationReport {
    bool secure;
    std::vector<Finding> findings;
    std::vector<IommuGroup> iommuGroups;
    std::vector<DeviceAssessment> devices;
};
```

每个 `Finding` 包含严重级别、稳定代码、目标设备、失败组件、配置偏移、
目标到根设备的完整路径以及可读说明。`summary()` 输出适合日志记录的分组与
错误证据。

## 测试覆盖

自包含测试不依赖 gtest，直接构造原始配置字节，覆盖：

- Root Port + Upstream Port + 多 Downstream Port 的合法拓扑；
- `V/B/R/C/U` 每一位缺失或不受支持；
- 缺失整个 ACS 能力；
- Legacy/Extended 能力链未对齐、越界、环路与截断；
- 合法 ATS、缺失 Translation Blocking、Direct Translated P2P；
- ATS 相邻租户 BAR 暴露；
- SR-IOV + ARI 缺失、ARI 合法隔离、PF/VF 跟踪；
- 拓扑环与配置攻击不会导致扫描挂起。
