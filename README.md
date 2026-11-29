# acpivfy — ACPI 安全固件表静态核验库

面向内核启动预检 / IOMMU 初始化门禁的 C++17 头文件库，在信任并消费
BIOS/UEFI 提供的安全固件表之前，对 **DMAR、IVRS、TPM2、SDEV** 四类表做
二进制结构与物理内存边界静态核验。零第三方依赖，仅使用 C++17 标准库。

在 `c++ -std=c++17 -Wall -Wextra -Wconversion -Werror`（含 `-pedantic`）下
零告警编译，并支持多翻译单元包含。

## 目录结构

- `include/acpivfy/acpivfy.hpp`：单一聚合入口，包含整个库。
- `include/acpivfy/sdt.hpp`：36 字节 SDT 表头、签名识别、Length 边界与
  8-bit 累加校验和（模 256 必须为 0）。
- `include/acpivfy/endian.hpp`：小端序、带边界检查的二进制读取与溢出安全加法。
- `include/acpivfy/types.hpp`：四类表的值语义解码结构与物理内存图模型。
- `include/acpivfy/dmar.hpp`：DMAR / DRHD / RMRR / ATSR / RHSA / Device Scope。
- `include/acpivfy/ivrs.hpp`：IVRS / IVHD(0x10/0x11/0x40) / IVMD(0x20/0x21/0x22)。
- `include/acpivfy/tpm2.hpp`：TPM2 Start Method、Control Area、LAML/LASA 日志区。
- `include/acpivfy/sdev.hpp`：SDEV ACPI Namespace 与 PCIe Endpoint 条目。
- `include/acpivfy/ranges.hpp`：RMRR/IVMD 共用的对齐、越界、RAM/内核重叠规则。
- `include/acpivfy/verifier.hpp`：统一入口 `VerifyAcpiTable` 与 `VerifyOptions`。
- `include/acpivfy/report.hpp`：稳定的诊断码（`Code`）、严重级别与 `Report`。
- `tests/`：零依赖自包含单元测试与固件表构造工具。

## 快速使用

```cpp
#include "acpivfy/acpivfy.hpp"

acpivfy::MemoryMap map;
map.AddRegion(0x0, 0x80000000ULL, acpivfy::MemType::kUsableRam);
map.AddRegion(0xFED00000ULL, 0x100000ULL, acpivfy::MemType::kMmio);

acpivfy::VerifyOptions options;
options.memory_map = &map;                       // 为空则仅做结构核验
options.max_physical_address = 1ULL << 52;

acpivfy::VerifyResult result =
    acpivfy::VerifyAcpiTable(table_bytes, table_size, options);

if (!result.Ok()) {                              // 仅 error 判定失败
    for (const auto& issue : result.report.Issues()) {
        // issue.severity / issue.code / issue.message / issue.offset
    }
}
const auto* dmar = std::get_if<acpivfy::DmarTable>(&result.table);
```

`Report::Ok()` 只受 `error` 影响；安全降级类问题（如关闭中断重映射、置位
X2APIC_OPT_OUT）以 `warning` 上报，不单独阻断，但会保留完整审计轨迹。

## 核验与威胁覆盖

- 通用表头：截断、Length 与镜像不一致、Length 小于 36、表过大、校验和破坏。
- 变长结构：`Length=0` 立即报错返回，杜绝死循环；所有 `offset+length` 走
  溢出检查并禁止越过表镜像；未知条目类型按策略告警跳过或拒绝。
- DMAR：
  - Host Address Width、`INTR_REMAP`(bit0)、`X2APIC_OPT_OUT`(bit1) 解码。
  - DRHD/RMRR/ATSR/RHSA 全结构与 Device Scope PCI 路径（device≤31、function≤7）。
  - `INCLUDE_PCI_ALL` 唯一性；DRHD 寄存器基址必须落在 MMIO，禁止别名 RAM/内核。
  - RMRR 强制 `Base<=Limit`、4 KiB 对齐，且禁止与 Usable RAM / 内核 /
    Hypervisor 重叠——拦截把可写 RAM 伪装成设备直通保留区的 DMA 注入。
- IVRS：
  - IVinfo（含 EFRSup）、三型 IVHD 固定头与按类型分长的设备条目。
  - 保留/未知 IVHD 条目类型拒绝；设备条目越界截断拒绝。
  - IVMD 长度溢出安全、`Base/Length` 对齐与 RAM/内核重叠拦截。
- TPM2：
  - Start Method 白名单（1/2/3/6/7/8/11/12），非法值拒绝。
  - Control Area 非零、不越界、不得指向 Usable RAM/内核。
  - LASA/LAML 日志区溢出、越物理地址上限、侵入 RAM、对齐与配对一致性。
- SDEV：
  - ACPI Namespace 条目 NUL 终止、vendor 数据不越条目。
  - PCIe Endpoint 段/总线/设备/功能范围校验与总线区间单调性。

## 内存图语义

`MemoryMap::AddRegion` 拒绝零长度、地址回绕和区间重叠。区域类型区分
`kUsableRam`、`kReserved`、`kAcpiReclaimable`、`kAcpiNvs`、`kMmio`、
`kKernelImage`、`kHypervisor`。保留区（RMRR/IVMD）只允许落在非 Usable RAM、
非内核/Hypervisor 的地址空间，并满足页对齐与物理地址上限。

## 构建与测试

直接 Make：

```sh
make test
```

或 CMake：

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

测试为零依赖的独立可执行文件，覆盖合法四表通过、RMRR/IVMD 侵入 Usable RAM
拦截、DRHD 缺中断重映射标志告警、TPM2 日志区越界、变长条目 `Length=0`
防死循环、截断表与校验和破坏等场景，当前共 58 项断言全部通过。
