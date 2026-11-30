# pcie_ecam

零外部依赖的 C++17 PCIe ECAM 配置空间、BAR 探测、桥窗口分配与 MMIO 路由模型，
面向 VMM 设备总线模块和固件 PCIe 枚举器。

实现全部位于 `include/pcie_ecam.hpp`，可直接嵌入；`src/pcie_ecam.cpp` 仅提供
可链接的版本锚点。默认使用以下告警集编译且保持零告警：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## 功能

- 标准 4 KiB/function ECAM 解码：`ecamBase + (bus << 20) + (device << 15) +
  (function << 12) + register`，支持 1/2/4 字节对齐读写。
- Type 0 Endpoint：6 个 BAR 槽；Type 1 Bridge：2 个 BAR 槽、Primary/Secondary/
  Subordinate Bus、Memory Base/Limit、Prefetchable Base/Limit 及 64 位扩展寄存器。
- 只读字段和 RW1C Status 位掩码；写入只读低位不会改变 BAR 的 MMIO/IO、32/64 位、
  Prefetchable 属性。
- BAR 尺寸探测：写 `0xFFFFFFFF` 后回读标志与尺寸掩码；64 位 BAR 占用相邻两个槽位，
  低槽 32 位写不会越过槽边界修改高槽。
- 递归 DFS 总线号分配：设置 Secondary，并在子树完成后回填 Subordinate。
- 自底向上的 IO / 32 位非预取 MMIO / 64 位预取窗口聚合；大 BAR 优先降序排列，
  BAR 按自身尺寸自然对齐，桥窗口按 1 MiB（IO 为 4 KiB）边界对齐。
- 32 位非预取窗口严格限制在 4 GiB 以下；资源不足返回区分 IO、MMIO32、
  Prefetchable 的精确错误，规划失败时不修改任何配置。
- MMIO 路由：逐级检查桥 `Command.MSE` 和转发窗口，返回目标 Function、BAR 槽和
  偏移；支持重叠映射拒绝、禁用 MSE 屏蔽以及桥窗口黑洞检测。
- `RoutingTable` 提供构建后 O(log n) 的地址查表接口。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

测试覆盖 ECAM/BDF 解码、Type 0/Type 1 布局、RW1C、BAR 探测序列、64 位双槽配对、
三级嵌套桥、总线号 DFS、1 MiB 窗口对齐、4 GiB 以上 64 位 BAR、资源耗尽回滚、
重叠映射拒绝，以及禁用桥 MSE 后的路由屏蔽。

## 快速使用

```cpp
#include "pcie_ecam.hpp"

pcie::HostBridgeConfig host;
host.ecamBase = 0xE0000000ULL;
host.rootBus = 0;
host.mmio32 = {0x80000000ULL, 0xB0000000ULL};
host.prefetch = {0x100000000ULL, 0x2000000000ULL};

pcie::PcieTopology topology(host);

pcie::Function& bridge =
    topology.rootBus().addDevice(1).addFunction(
        pcie::HeaderType::Type1, 0x1000, 0x0001);
pcie::Bus& childBus = bridge.createSecondaryBus();

pcie::Function& endpoint =
    childBus.addDevice(0).addFunction(
        pcie::HeaderType::Type0, 0x2000, 0x0002);
endpoint.addBar(pcie::BarKind::Mmio32, 0x100000, false);
endpoint.addBar(pcie::BarKind::Mmio64, 0x80000000ULL, true);

if (topology.enumerate() != pcie::Status::Ok) {
    return;
}

topology.setMemorySpaceEnabled(true);

pcie::RouteResult route = topology.route(endpoint.bars()[0].address + 0x40);
```

`HostBridgeConfig` 的窗口使用 `[base, limit)`。`enumerate()` 只编程地址与窗口，
不自动打开 MSE；资源不足或总线号耗尽时，总线和 BAR 保持调用前状态。成功路由时
`route.status == pcie::Status::Ok`，`route.target == &endpoint`，`route.barSlot == 0`，
`route.offset == 0x40`。

## 主要接口

- `pcie::PcieTopology`：持有根总线和宿主窗口；`assignBusNumbers()`、
  `allocateResources()`、`enumerate()`、`route()`、`validateRouting()`、
  `buildRoutingTable()`、ECAM 读写。
- `pcie::Bus` / `pcie::Device` / `pcie::Function`：构建设备树、添加 BAR、访问配置空间。
- `pcie::RoutingTable`：无重叠插入的 MMIO 路由表，`lookup()` 返回 BAR 偏移或屏蔽原因。
- `pcie::Status` / `pcie::statusMessage()`：所有失败路径返回明确状态。
- `pcie::BridgeWindow`：按桥寄存器解码的转发窗口（含 inclusive limit）。

`RoutingTable` 保存构建时的 MSE 快照；切换 Command.MSE 后需要重新构建。

## 编码约定

- 桥没有资源时使用 `limit < base` 的寄存器编码表示窗口关闭。
- 64 位 BAR 的探测需要分别向低槽和高槽写 `0xFFFFFFFF`，这是 PCI 规范要求；
  低槽写入不影响高槽。
- `enumerate()` 成功后才提交总线号和地址；资源规划失败不会产生部分写入。
- 32 位 BAR 最大 2 GiB；更大的 MMIO BAR 必须使用 64 位 BAR 并放入预取窗口。
- 32 位预取 BAR 只能落在宿主预取窗口的 4 GiB 以下部分。
