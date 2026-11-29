# firmware_audit

可嵌入的 C++17 固件快照交叉隔离审计静态库，零第三方依赖，按
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 构建。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

构建产物为 `libfirmware_audit.a`，公开头文件为
`include/firmware_audit/firmware_audit.h`。实现不依赖平台 SDK 或第三方库。

## API

```cpp
#include "firmware_audit/firmware_audit.h"

firmware_audit::FirmwareAuditInput snapshot;
snapshot.smbios3.entry_point = entry_point_bytes;       // 24 bytes
snapshot.smbios3.entry_point_address = entry_phys;
snapshot.smbios3.structure_table = table_bytes;
snapshot.mcfg = {mcfg_phys, mcfg_bytes};
snapshot.facs = {facs_phys, facs_bytes};
snapshot.memory_map = descriptors;                      // or parse raw map
snapshot.smram_tseg_regions = smram_tseg_regions;

const firmware_audit::AuditResult result =
    firmware_audit::AuditFirmware(snapshot);
if (!result.ok()) {
  for (const auto& issue : result.issues) {
    // issue.code is stable; issue.message is diagnostic text.
  }
}
```

原始 `GetMemoryMap()` 缓冲区可先通过
`ParseUefiMemoryMap(const UefiMemoryMapBuffer&)` 转换为 `MemoryDescriptor`
列表；解析器支持 40 字节标准描述符和更大的对齐步长。

## 审核不变量

- SMBIOS 3.x 入口点校验 `_SM3_`、长度、主版本与 24 字节和无符号低 8 位；
  结构表逐项验证 4 字节头、定长区、连续两个 NUL 的字符串终止、唯一
  `handle` 以及 Type 127。
- `MCFG` 校验 36 字节 ACPI 头、8 字节保留区、整表和、16 字节分配条目、
  bus 顺序、1 MiB 对齐、无回绕窗口、同 segment bus 区间和任意物理窗口
  不重叠。
- `FACS` 校验签名、长度、32/64 位唤醒向量互斥、16 字节对齐，并要求向量
  落在 `EfiLoaderCode`、`EfiBootServicesCode` 或
  `EfiRuntimeServicesCode` 且不落入 SMRAM/TSEG。
- SMBIOS 入口点/结构表、`MCFG`、`FACS` 必须由
  `EfiACPIReclaimMemory`、`EfiACPIMemoryNVS` 或
  `EfiRuntimeServicesData` 完整覆盖，且与 SMRAM/TSEG 零交集。
- `MCFG` 物理窗口必须由 `EfiMemoryMappedIO` 或
  `EfiReservedMemoryType` 完整覆盖，并与常规内存、所有固件表及
  SMRAM/TSEG 零字节交集。

## 验收要求

1. **SMBIOS 3.x 64 位入口点与结构表边界/字符串终止核验**：解析 24 字节 SMBIOS 3.x 入口点，校验锚点 `"_SM3_"`、`length == 0x18`、`major_ver == 3` 及 24 字节无符号和低 8 位为 `0`；自 `struct_table_addr` 在 `struct_table_max_size` 边界内顺序遍历每条 SMBIOS 结构（4 字节头 `type`、`length >= 4`、`handle`），跳过定长区后严格扫描以连续两个 `\0`（`0x00 0x00`）结尾的字符串集（无字符串时亦须紧跟双 `\0`），阻断定长区或字符串区越出 `struct_table_max_size`、重复 `handle` 以及缺失 Type `127`（End-of-Table）终止结构。
2. **ACPI `MCFG` MMCONFIG 窗口几何与 `FACS` S3 唤醒向量审计**：校验 `MCFG` 标准 36 字节 ACPI 头（签名 `"MCFG"`、`length >= 44`、整表字节和低 8 位为 `0`、8 字节保留区全零）及后续 16 字节分配条目 `(base_addr, pci_seg_group, start_bus, end_bus, reserved)`；强制每条 `start_bus <= end_bus`、`reserved == 0`、`base_addr` 按 `1 MiB` 对齐且覆盖长度 `(end_bus - start_bus + 1) * 1 MiB` 无 64 位回绕，阻断同一 `pci_seg_group` 内总线号区间重叠及任意两条目的物理 MMCONFIG 地址区间重叠；校验 `FACS`（签名 `"FACS"`、`length >= 64`）的 32 位 `firmware_waking_vector` 与 64 位 `x_firmware_waking_vector`，阻断两者同时非零产生歧义、未对齐，或唤醒向量指向 `EfiConventionalMemory`/未映射区/MMIO/`SMRAM` 等非法执行区。
3. **UEFI Memory Map 跨表物理内存类型归属与 SMRAM/TSEG 零重叠核验**：解析 UEFI Memory Map 描述符列表（先核验描述符自身无物理地址回绕与区间重叠）及平台 `SMRAM`/`TSEG` 保护区间；强制核验 SMBIOS 入口点与完整结构表、ACPI `MCFG` 与 `FACS` 表均严格位于受保护固件内存类型（`EfiACPIReclaimMemory`、`EfiACPIMemoryNVS` 或 `EfiRuntimeServicesData`）内，严禁落入 `EfiConventionalMemory` 或与 `SMRAM`/`TSEG` 重叠；强制核验每一条 `MCFG` MMCONFIG 物理窗口均完全落于 `EfiMemoryMappedIO`/`EfiReservedMemoryType` 区间内，且与所有 `EfiConventionalMemory`、ACPI/SMBIOS 固件表及 `SMRAM`/`TSEG` 严格保持零字节交集。

交付头文件、源码、构建配置与单元测试，覆盖合法 UEFI Memory Map + SMBIOS 3.x + `MCFG` + `FACS` 全量隔离通过、SMBIOS 校验和错误与缺失双 NUL/Type 127 越界、`MCFG` 双条目总线或物理窗口重叠、`MCFG` 窗口跨界覆盖常规内存或 `SMRAM/TSEG`、`FACS` 唤醒向量指向 `SMRAM` 或双向量冲突，以及 SMBIOS 表误置于 `EfiConventionalMemory` 等系统安全场景。
