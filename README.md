# NFIT 安全校验库

`nfit_security` 是纯 C++17、零第三方依赖的 ACPI NFIT（NVDIMM Firmware Interface Table）解码与安全校验库，面向操作系统存储子系统、固件审计工具和启动期可信检查组件。

库只处理调用方提供的原始字节缓冲区，不执行表中的任何 AML、DSM 或寄存器操作。所有多字节整数均按 ACPI 小端编码手动读取，避免未对齐访问和主机字节序假设。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

需要支持 C++17 的编译器和 CMake 3.16+。测试使用仓库内的最小断言框架，不依赖 GoogleTest 或其他第三方库。

也可以直接编译测试：

```sh
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Iinclude \
  src/nfit.cpp tests/test_nfit.cpp -o nfit_tests
./nfit_tests
```

## 主要接口

公共头文件为 `include/nfit_security/nfit.hpp`，静态库目标为 `nfit_security`。

```cpp
#include "nfit_security/nfit.hpp"

using namespace nfit_security;

ValidationOptions options;
options.host_reserved_ranges.push_back(
    PhysicalRange{0xE0000000ULL, 0x20000000ULL, "MMIO"});

NfitParseResult result = parse_nfit(table_bytes, options);
if (!result.ok) {
    std::cerr << result.report.to_string();
    return EXIT_FAILURE;
}

for (const SpaRange& spa : result.table.spa_ranges) {
    std::cout << spa.index << ' ' << spa.address_guid.canonical_string()
              << ' ' << spa.base << ' ' << spa.length << '\n';
}

const SpaRange* spa = result.table.find_spa(1);
if (spa != nullptr && spa->physical_range().contains(0x100001000ULL)) {
    // 该地址属于已通过全部安全不变量的 SPA 区间。
}
```

也可以分阶段调用：

- `decode_nfit(data, size, report)`：解码 ACPI 头和变长子结构。
- `validate_nfit(table, options, report)`：执行跨引用、地址地图和策略校验。
- `parse_nfit(...)`：一次性完成解码与校验。
- `NfitTable::find_spa()`、`find_interleave()`、`find_control_region()`、`ranges_containing()`、`mappings_for_spa()`、`flush_hints_for_device()`：安全区域和拓扑查询。

`ValidationReport` 保留每条问题的错误码、人类可读信息、缓冲区偏移、结构类型和结构索引；`ok()` 仅在没有 Error 级问题时为真。

## 已支持结构与检查

| Type | 结构 | 解码要点 |
| --- | --- | --- |
| 0 | SPA Range | 56 字节基础布局、4 字节保留、16 字节混合端序 GUID、base/length/attribute、ACPI 6.4 Location Cookie |
| 1 | NVDIMM Region Mapping | 48 字节完整布局、设备句柄、物理/区域 ID、三类索引、region size/offset/base、interleave ways、state flags 和保留字 |
| 2 | Interleave | 索引、行数、line size、`uint32_t` offset 数组；使用 64 位 checked multiplication 计算数组和乘积 |
| 4 | Control Region | 80 字节布局、PCI/子系统标识、Valid Fields、制造信息、寄存器偏移/宽度、Control Flags 和两段保留区 |
| 6 | Flush Hint Address | 16 字节固定头、6 字节保留、设备句柄、计数和 `uint64_t` 地址数组 |
| 3/5/7 及未知类型 | 原始子结构 | 按公共 Type/Length 顺序遍历并保留原始字节；可按策略拒绝未知 Type |

表头检查包括：

- 40 字节 NFIT 专用头边界；
- `NFIT` 签名；
- ACPI `Length` 不小于 40 且不超出调用方缓冲区；
- 整表字节累加和模 256 为零；
- 偏移 36 的 NFIT 4 字节保留区全零。

## 核心安全不变量

- SPA GUID 必须位于默认受信列表或调用方允许列表；默认列表包含 ACPI 定义的持久内存、Control Region、Block Data Window、易失内存和四类虚拟 CD/Disk GUID。
- 非虚拟 SPA 的 `SPA_Range_Structure_Index` 不得为 0；SPA 索引不得重复。虚拟 CD/Disk 按 ACPI 规范允许索引为 0，但仍受重复索引规则约束。
- SPA base 和 length 必须按调用方页大小（默认 4096）对齐。
- `base + length` 使用溢出检查，禁止 64 位地址回绕。
- 所有有效 SPA 区间两两不得重叠。
- SPA 不得与调用方提供的 E820 保留内存、传统 DRAM 禁区或 MMIO 范围相交。
- Region Mapping 引用的 SPA、Interleave、Control Region 索引必须在对应类型表中存在；不同类型使用独立索引命名空间。
- Mapping 的 `Region_Size` 不得超过所引用 SPA 的长度；`Region_Offset + Region_Size` 执行溢出检查。
- Mapping 的 `Interleave_Ways` 与 Interleave 的 `Number_of_Lines_Described` 一致性检查。
- Interleave 的 `line_count * line_size` 使用无溢出乘法；offset 数组所需字节必须完全落在子结构 Length 内。
- Type 0/1/4/6 的保留字段、保留位和未定义标志位均被检查；恶意表中的非零保留或保留标志位会产生明确错误码。

## 测试覆盖

`tests/test_nfit.cpp` 包含 8 个测试组、151 条断言，覆盖：

- 双交错通道、双 Control Region、双 Mapping 和双 Flush Hint 的合法 NFIT；
- 表校验和错误、签名错误、表头保留区非零、缓冲区过短、Length 越界和子结构截断；
- 未知 GUID、SPA 索引为 0/重复、虚拟设备零索引例外和受信 Control GUID；
- 页对齐失败、64 位回绕、SPA 互相重叠、与 E820/MMIO 禁区冲突和宿主范围自身溢出；
- SPA/Interleave/Control 悬空引用、Interleave Ways 不匹配、Mapping 超长和 Mapping 偏移溢出；
- Interleave offset 数组越界、checked multiplication 和最大计数/line size；
- SPA/Mapping/Control/Flush 的保留字段与未定义标志位拒收；
- 未知 NFIT 类型默认保留与严格拒绝策略。

测试还在 AddressSanitizer、UndefinedBehaviorSanitizer 和 `-Werror -Wall -Wextra -Wpedantic -Wshadow -Wconversion` 下通过。

## 设计边界

该库是静态校验器，不负责从固件物理地址定位 NFIT、解析 RSDP/RSDT/XSDT、读取 `/sys/firmware/acpi/tables/NFIT` 或执行 NVDIMM _DSM。调用方负责获取原始表字节、提供可信 E820/MMIO 地图，并在 `result.ok()` 为真后再映射或使用区域。
