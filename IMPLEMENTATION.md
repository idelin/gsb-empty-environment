# SRMMU 硬隔离裁决库

纯 C++17 标准库实现，无第三方依赖。核心代码位于 `include/srmmu/srmmu.hpp` 与 `src/srmmu.cpp`，自包含单元测试位于 `tests/test_srmmu.cpp`。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接编译测试：

```sh
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Iinclude \
  tests/test_srmmu.cpp src/srmmu.cpp -o srmmu_unit_tests
./srmmu_unit_tests
```

当前测试包含 304 项断言检查，并在 AddressSanitizer/UBSan 下通过。

## 寄存器与字节序

- 所有页表字和寄存器快照均按 SPARC 大端序解析。
- `RegisterSnapshot::fromBigEndianWords` 按 `CR, CTPR, CTX, SFSR, SFAR` 解析连续 20 字节。
- CR 低三位按通用 SRMMU/LEON3 快照约定解释：`E=bit0`、`NF=bit1`、`BM=bit2`。
- CTX 使用低 8 位选择 256 项上下文表。

## 页表编码与遍历

表项低 2 位为 ET：

| ET | 含义 | 处理 |
|---:|---|---|
| `00` | Invalid | `InvalidEntry` 故障 |
| `01` | PTD | 继续遍历下一级表 |
| `10` | PTE | 终止并做 ACC/地址裁决 |
| `11` | Reserved | `Translation` 故障 |

指针和物理基址编码：

- CTPR/PTD：`physical_address >> 4` 存入字的高位字段；解码为 `(word & 0xFFFFFFF0) << 4`。
- PTE 物理页基址：`(word & 0xFFFFFF00) << 4`；低字节保存 `C/D/R`、3 位 ACC 和 ET。
- ACC 位于 PTE `[4:2]`，由 `(word >> 2) & 7` 提取。

地址索引和覆盖范围：

| 层级 | 虚拟地址索引 | 区域大小 |
|---|---|---:|
| Context | `CTPR_base + CTX * 4` | 上下文表项 |
| L1 | `VA[31:24]` | 16 MiB |
| L2 | `VA[23:18]` | 256 KiB |
| L3 | `VA[17:12]` | 4 KiB |

L1 或 L2 中直接出现 PTE 时分别按 16 MiB、256 KiB 大页处理，并校验解码后的物理基址自然对齐；L3 PTE 按 4 KiB 页处理。

## ACC 八态矩阵

类别顺序为用户读、监管读、用户执行、监管执行、用户写、监管写：

| ACC | 用户 R | 用户 W | 用户 X | 监管 R | 监管 W | 监管 X |
|---:|:---:|:---:|:---:|:---:|:---:|:---:|
| 0 | 是 | 否 | 否 | 是 | 否 | 否 |
| 1 | 是 | 是 | 否 | 是 | 是 | 否 |
| 2 | 是 | 否 | 是 | 是 | 否 | 是 |
| 3 | 是 | 是 | 是 | 是 | 是 | 是 |
| 4 | 否 | 否 | 是 | 否 | 否 | 是 |
| 5 | 是 | 否 | 否 | 是 | 是 | 否 |
| 6 | 否 | 否 | 否 | 是 | 否 | 是 |
| 7 | 否 | 否 | 否 | 是 | 是 | 是 |

因此 `ACC=4` 只允许执行、禁止数据读写；`ACC=6/7` 的用户访问一律拒绝。用户访问 `ACC=6/7` 时锁存 `PrivilegeViolation`（FT=3），其余矩阵拒绝锁存 `AccessProtection`（FT=2）。

标准 ASI 映射到 SFSR `AT[2:0]` 的访问类别索引：

| ASI | 含义 | 操作 | AT |
|---:|---|---|---:|
| `0x08` | 用户指令 | Execute | 2 |
| `0x09` | 监管指令 | Execute | 3 |
| `0x0A` | 用户数据 | Read/Write | 0/4 |
| `0x0B` | 监管数据 | Read/Write | 1/5 |
| `0x1C` | LEON 物理直通 | 仅监管态 | 按操作和特权编码 |

## SFSR/SFAR 语义

SFSR 位域按参考 SRMMU 模型打包：

| 位段 | 字段 |
|---|---|
| `bit0` | OW，覆盖位 |
| `bit1` | FV，故障有效 |
| `[4:2]` | FT 故障类型 |
| `[7:5]` | AT 访问类别 |
| `[9:8]` | L 表级：0 Context、1 L1、2 L2、3 L3 |
| `[23:16]` | 触发故障的 ASI |

引擎保留当前 SFSR/SFAR。新故障发生时，若旧 SFSR 非零，则新 SFSR 设置 OW；`clearFaultStatus()` 可模拟软件读取/清除。故障的 `SFAR` 记录触发访问的 32 位虚拟地址。

权限拒绝按参考 SRMMU 打包 FT/AT，SFSR 的 `L` 保持 0；`FaultInfo.level` 仍记录终止 PTE 所在的 L1/L2/L3。表遍历、无效/保留表项和大页对齐故障则编码对应的 `L`。

## 突发拆段与地址回绕

`MemoryRequest.length` 表示突发字节数。引擎先在 32 位地址空间回绕点 `0x100000000` 拆段，再以当前地址的页表映射大小（4 KiB、256 KiB 或 16 MiB）作为段边界。每个段独立完成转换、对齐和权限裁决；任一段失败即锁存该段起始地址对应的 SFSR/SFAR。

用户态使用 ASI `0x1C` 时直接判定特权违例，不进行直通转换。`SrmmuEngine::writeMmuRegister()` 对非监管态写 CR/CTPR/CTX/SFSR/SFAR 返回拒绝且不修改寄存器快照。

## 跨上下文别名审计

`auditCrossContextAliases()` 扫描指定上下文（默认可扫描 0–255）的完整三级表，收集所有终态 PTE 表示的物理区间，并用区间重叠和并查集分组。不同上下文的重叠映射会进入 `AuditReport.aliases`。

`AuditOptions.exclusivePhysicalPages` 声明独占物理页基址；若跨上下文别名触及这些页，`AuditReport::hasExclusiveCrossContextAlias()` 返回 `true`，对应隔离泄露。未声明独占页时，函数仍报告普通跨上下文别名，便于审计共享映射。

## 用法示例

```cpp
#include "srmmu/srmmu.hpp"

srmmu::MemoryImage memory(page_table_bytes);
srmmu::RegisterSnapshot registers =
    srmmu::RegisterSnapshot::fromBigEndianWords(snapshot_bytes, 20);

srmmu::SrmmuEngine engine(memory, registers);
srmmu::MemoryRequest request{
    0x00000FFCU, 16,
    srmmu::kAsiUserData,
    srmmu::AccessOperation::Read,
    false
};

srmmu::AccessOutcome outcome = engine.access(request);
if (!outcome.allowed) {
    // engine.registers().sfsr / sfar contain the latched SRMMU fault.
}
```
