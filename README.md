服务器裸金属与虚拟化宿主在引导阶段解析 BIOS/UEFI 提供的 ACPI `DMAR`（Intel VT-d）与 `IVRS`（AMD-Vi）固件表前，需要一套可嵌入内核早期引导与固件审计器的 C++17 核验库（零外部依赖，仅提供头文件与库接口，按 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译），直接解析原始小端 ACPI 二进制表并校验 DMA 重映射硬件单元与保留内存区（RMRR/IVMD），阻断恶意固件通过伪造 RMRR/IVMD 将内核敏感内存暴露给直通设备 DMA（经典固件 DMA 攻击）。库须实现：1）严格校验标准 36 字节 ACPI SDT 表头（签名 `DMAR`/`IVRS`、总长度边界、全表字节和模 256 等于 0），并顺序遍历所有变长子结构，拦截子结构长度小于最小头部、64 位回绕、越出表总长或尾部悬空字节；2）解析 `DMAR` 表的 `Host Address Width`（HAW）、`Flags`（`INTR_REMAP`、`X2APIC_OPT_OUT`、`DMA_CTRL_PLATFORM_OPT_IN_FLAG`）及子结构 `DRHD`（寄存器基址 4KB 对齐、Segment、Device Scope 路径解析与 `INCLUDE_PCI_ALL` 唯一性约束）、`RMRR`（Reserved Memory Region Reporting）与 `ATSR`；解析 `IVRS` 表的 `IVHD`（类型 `0x10`/`0x11`/`0x40` 及内部 4/8 字节设备表项如 Range/Alias/Extended）与 `IVMD`（Memory Definition Block）；3）结合输入的系统 E820/UEFI 物理内存图（Conventional RAM、Kernel/Hypervisor Text/Data、ACPI Reserved、MMIO）执行安全策略审计：阻断任何 `RMRR` 或 `IVMD` 区间未 4KB 对齐、`base >= limit`、超出物理地址宽度、落入内核/Hypervisor 代码数据区或常规可用 RAM（而非固件保留区），以及阻断两个 `DRHD`/`IVHD` 单元对同一 `(Segment, BDF)` 声明冲突归属或存在未覆盖设备的孤立 PCIe 段；4）提供完整单元测试覆盖合法 DMAR/IVRS 表、校验和篡改、RMRR 越权覆盖内核 RAM、IVMD 地址回绕、重复 `INCLUDE_PCI_ALL` 与 BDF 归属冲突。

## 实现概览

- 公共头文件：`include/acpi_dma.hpp`，兼容入口：`include/acpi_dma.h`
- 静态库：`acpi_dma`
- 解析接口：`parse_table_header`、`parse_dmar`、`parse_ivrs`
- 审计接口：`audit_dmar`、`audit_ivrs`、`audit_platform`
- 无异常错误传递：`Result<T>` + `Error { code, offset, detail }`
- 所有固件整数按小端读取；不依赖 ACPI 头文件、内核头文件或第三方库

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库与测试均以 C++17、`-Wall -Wextra -Wconversion -Werror` 构建。若 macOS 上的
`/usr/bin/ar` 因 Command Line Tools 未激活而不可用，CMake 会自动改用
`/Library/Developer/CommandLineTools/usr/bin/ar`。

## 使用示例

```cpp
#include "acpi_dma.hpp"

std::vector<std::uint8_t> dmar_bytes = /* 原始 ACPI DMAR 表 */;
std::vector<std::uint8_t> ivrs_bytes = /* 原始 ACPI IVRS 表 */;

acpi_dma::MemoryMap memory_map{
    {0x00100000, 0x00400000, acpi_dma::MemoryType::KernelText, "kernel text"},
    {0x00400000, 0x01000000, acpi_dma::MemoryType::KernelData, "kernel data"},
    {0x01000000, 0x10000000, acpi_dma::MemoryType::ConventionalRam, "RAM"},
    {0x10000000, 0x10001000, acpi_dma::MemoryType::AcpiReserved, "firmware scratch"},
    {0xF0000000, 0x100000000ULL, acpi_dma::MemoryType::Mmio, "MMIO"},
};

acpi_dma::PciInventory devices{
    {0, acpi_dma::make_bdf(2, 3, 0), "passthrough NIC"},
};

auto dmar = acpi_dma::parse_dmar(dmar_bytes);
if (!dmar) {
    // dmar.error().code / offset / detail
    return 1;
}

auto dmar_audit = acpi_dma::audit_dmar(dmar.value(), memory_map, devices);
if (dmar_audit.blocked()) {
    for (const auto& finding : dmar_audit.findings) {
        // 固件表包含可阻断启动的 DMA 重映射风险
    }
    return 1;
}

auto ivrs = acpi_dma::parse_ivrs(ivrs_bytes);
if (ivrs) {
    auto ivrs_audit = acpi_dma::audit_ivrs(ivrs.value(), memory_map, devices);
    if (ivrs_audit.blocked()) {
        return 1;
    }
}
```

## 安全策略

解析阶段拒绝非法签名、越界长度、非零校验和、短子表、未知子表、悬空尾部字节、
非法 Device Scope 路径、未对齐 DRHD/IVHD 基址、非零保留位及同一 Segment
内重复的 `INCLUDE_PCI_ALL`。

审计阶段对每个 RMRR/IVMD 检查 4 KiB 对齐、非空区间、物理地址宽度、内核/
Hypervisor 代码数据区重叠、Conventional RAM 重叠，以及区间是否完全由
ACPI Reserved、Firmware Reserved、MMIO 或 Reserved 覆盖。BDF 审计使用
`(Segment, BDF)` 区间归属，支持 DRHD Device Scope、`INCLUDE_PCI_ALL`、
IVHD Select/All/Range/Alias/Extended 表项。显式 Device Scope/Select/Range
优先于同段 `INCLUDE_PCI_ALL`/IVHD All 兜底归属；可选 PCI 清单用于发现未归属
设备，并检查 RMRR/ATSR/PCI 清单引用的孤立 PCIe 段。

`AuditOptions` 可关闭固件保留区全覆盖、BDF 冲突、孤立段或未归属设备检查，
也可用 `physical_address_width_override` 覆盖表内宽度字段。IVRS 未声明
`PASize` 时默认按 52 位执行审计，可用 `fallback_physical_address_width` 调整。
