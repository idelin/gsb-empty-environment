# RISC-V IOMMU 静态安全审计库

可嵌入 Hypervisor 的 C++17 静态库，用于在启用 PCIe 直通前审计 RISC-V
IOMMU v1.0 配置。库只依赖 C++17 标准库，通过 `MemoryReader` 读取目标系统
物理内存，不绑定 Linux、QEMU 或任何板级框架。

## 覆盖范围

- `ddtp` 模式解析：拒绝 `Bare`/`Off`，支持 `1LVL`、`2LVL`、`3LVL`。
- 64 字节 Extended Device Context（在 DDT 叶页内按 `DDI[0]` 直接寻址）：
  `tc`、`iohgatp`（Sv39x4/Sv48x4、GSCID）、
  `ta`（PSCID）、`fsc`/`pdtp`、`msiptp`、`msi_addr_mask`/`pattern`。
- 扩展格式 DDT 索引：低 6 位、9 位、9 位，支持 24 位 `device_id`。
- PDT 1–3 级遍历与叶页内 64 字节 Process Context 校验，支持 20 位
  `process_id`。
- First-stage Sv39/Sv48：4 KiB/2 MiB/1 GiB/512 GiB leaf、`U=1`、保留位、
  `R=0,W=1` 非法编码及 superpage PPN 对齐检查。
- Second-stage Sv39x4/Sv48x4：强制 16 KiB 根表对齐、2048 项根表、完整
  `x4` 地址扩展及大页翻译。
- 合并全部可达 SPA 区间，按映射整体检查 Hypervisor 保护区、MMIO 白名单，
  大页跨越保护边界和高端 canonical 地址不会因偏移/回绕漏检。
- 跨设备 GSCID 安全域检查：不同安全域禁止复用 GSCID，同一 GSCID 也必须
  指向相同 second-stage 根表。
- MSI 地址识别：按 AIA 的 `extract()` 规则从 GPA 页号提取中断文件索引。
- 128 位 MSI PTE：Basic Translate (`M=3`) 与 MRIF (`M=1`)，校验 `V`、`C`、
  保留位、目标物理页，并强制目标页落在设备所属安全域授权的 IMSIC/MRIF
  区间内。

## 构建与测试

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。测试覆盖：

- 合法 `2LVL DDT + Sv39x4 + MSI Basic` 翻译；
- `ddtp=Bare` 全透传拦截；
- G-stage 根表 16 KiB 错位；
- 2 MiB 大页覆盖 Hypervisor 保护区；
- 跨安全域 GSCID 复用；
- 非法 `R=0,W=1` PTE；
- MSI PTE 越权指向宿主机 IMSIC；
- 3LVL DDT、3LVL PDT、Sv39 高端 canonical 地址、未授权 MMIO 与 MRIF。

## 嵌入示例

```cpp
#include "riscv_iommu_audit.hpp"

using namespace riscv_iommu_audit;

AuditRequest request;
request.devices.push_back(DeviceSpec{
    0x1234,
    "vm-a",
    (std::uint64_t{3} << 0) | (root_ppn << 10),
});

request.security_domains.push_back(SecurityDomain{
    "vm-a",
    {{0x900000, 4 * kPageSize}},
    {},
});

request.policy.hypervisor_protected_ranges = {
    {0x80000000, 0x02000000},
};
request.policy.mmio_ranges = {{0x40000000, 0x10000000}};
request.policy.authorized_mmio_ranges = {{0x40000000, 0x00100000}};

AuditReport report = audit(my_memory_reader, request);
if (!report.status.ok()) {
    for (const Diagnostic &d : report.status.diagnostics) {
        // d.code, d.address, d.message
    }
}
```

`AddressRange` 使用半开区间 `[begin, begin + size)`，`size` 必须非零。
`SecurityDomain` 中的地址是目标 SPA 区间；`mmio_ranges` 声明哪些 SPA 属于
MMIO，`authorized_mmio_ranges` 给出允许直通设备访问的子集。

## 接口分层

- `parse_ddtp`、`parse_device_context`、`parse_process_context`：纯内存结构解析。
- `walk_device_context`：从 `ddtp` + `device_id` 定位 DC。
- `walk_process_directory`、`walk_first_stage`、`walk_g_stage`：可单独复用的遍历器。
- `match_msi_address`、`translate_msi`：针对单个 GPA 的 MSI 识别与 128 位 PTE 校验。
- `audit`：完成设备族、两阶段地址空间、MSI、保护区和 MMIO 的整体静态审计。

`Status` 中的 `Diagnostic` 同时携带稳定错误码、相关地址和可读说明。审计采用
fail-closed 策略：任何不可读表项、保留位、非法编码、越界映射、预算耗尽或
授权缺失都会使 `Status::ok()` 返回 `false`。

## 静态审计假设

- DDT 使用 64 字节 Extended Device Context 格式，DDT 索引按扩展格式划分。
- 仅实现题目要求的 Sv39/Sv48 与 Sv39x4/Sv48x4；Sv57/Sv57x4 被视为不支持。
- PTE 的 bit 63:54 作为保留位拒绝；未实现 Svnapot/N/PBMT 扩展。
- `ta` 仅接受 V/ENS/SUM/PSCID；可选 QoS RCID/MCID 扩展不在本库审计范围内。
- 审计的是调用时刻的内存快照；调用方必须保证审计与启用设备之间不存在可绕过
  的配置变更或 TLB/IOATC 陈旧项。
