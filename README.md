# z/Architecture DAT 安全检查库

一个可嵌入大型机安全模拟宿主的纯 C++17 库。它不依赖操作系统、I/O、
异常或第三方库，提供大端 64 位 ASCE/表项解析、最多五级 DAT 转换、
Storage Key 与低地址保护判定，以及跨 ASCE 物理帧别名审计。

## 功能

- 精确解码 64 位 ASCE：Designation Type（Segment、Region-Third、
  Region-Second、Region-First）、Real-Space、Private-Space、Subspace
  Group、Storage-Alteration/Space-Switch 事件、52 位 TO 与 2 位 TL。
- 解析 RFTE、RSTE、RTTE、STE（FC=0/FC=1）和 PTE。
- 逐级校验 `[TF * 4 KiB, (TL + 1) * 4 KiB)` 表项范围、表项 Invalid
  位、表类型以及物理快照/主机物理上限。
- 支持 EDAT-1（STE FC=1，1 MiB 帧）和 EDAT-2（RTTE FC=1，2 GiB 帧），
  校验帧对齐、保留低位、溢出和目标范围，并按帧内虚拟偏移截断步进。
- 按逻辑 OR 累积路径中所有表项的 DAT-Protection（bit 54）。
- 按大端 7 位 Storage Key 的 ACC/Fetch-Protection 位及 4 位 PSW Key
  计算读、写、取指权限；PSW Key 0 为主密钥。
- 对绝对物理地址 `0..511` 与 `4096..4607` 的写操作实施低地址保护。
- 对多个 ASCE 的探测结果按 4 KiB 物理帧分组，报告不同地址空间指向
  同一物理帧但有效权限冲突的别名。
- 转换结果使用固定 5 项 trace，不依赖堆分配保存路径。

## 构建与测试

```sh
./build.sh
# 或
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

测试覆盖：五级正常转换、四个 ASCE 起始层级、TF/TL 越界、EDAT-1/2
正常大帧与未对齐拒绝、DAT-Protection 继承、Storage Key 与 IEP、
低地址前缀写阻断、跨 ASCE 冲突别名。

## 最小示例

```cpp
#include "zarch_dat.hpp"

std::vector<std::uint8_t> physical = /* 物理内存快照 */;
std::vector<std::uint8_t> keys =
    /* 每个 4 KiB 物理帧一个 7 位 Storage Key */;

zarch::dat::TranslationContext ctx;
ctx.memory = {physical.data(), physical.size(), physical.size()};
ctx.storage_keys = {keys.data(), keys.size()};
ctx.psw_key = 1;

auto result = zarch::dat::translate(
    raw_asce, virtual_address, zarch::dat::AccessType::Write, ctx, 1);
if (!result.ok()) {
    // result.fault 为具体翻译、保护或低地址拦截原因。
}
```

调用方负责把 ASCE 和表项以大端 64 位字传给解析函数，或先用
`zarch::dat::read_be64` 从物理快照读取。`host_physical_limit` 为
独占上限；为 0 时使用快照长度。Storage Key 字节按 z/Architecture
大端位序解释：bit 0-3 为 ACC（字节高半字节），bit 4 为
Fetch-Protection（`0x08`），bit 5-6 为 Reference/Change，bit 7
为保留位（`0x01`）。

## 位域摘要

| 字段 | 64 位字中的掩码 |
| --- | --- |
| ASCE TO / 表项 Origin | `~0xfff` |
| ASCE TL | `0x03` |
| ASCE DT | `0x0c` |
| ASCE Real-Space | `0x20` |
| ASCE Private-Space | `0x100` |
| TF | `0xc0` |
| Invalid (`I`) | `0x20`（PTE 为 `0x400`） |
| Table Type | `0x0c` |
| DAT-Protection (`P`) | `0x200` |
| EDAT Format-Control (`FC`) | `0x400` |
| 表项 TL | `0x03` |

`detect_conflicting_aliases` 接受显式探测地址，不会枚举 64 位虚拟
地址空间。它把每个成功翻译的探测结果按目标 4 KiB 物理帧分组，
仅比较不同 ASCE 值且有效权限集合不同的映射。这样可在不引入无限
表遍历或额外分配策略的前提下，完成租户间越界共享审计。

## 语义说明

- ASCE 的 Real-Space 位置位时，虚拟地址按架构定义直接作为实际地址，
  不读取 DAT 表。
- 表项 Origin、TF 和 TL 均按 4 KiB 页单位校验；父子表项通过 TL 与
  TF 描述下一级表的有效页区间。
- DAT-Protection 为写保护；读仍允许。取指还受 EDAT 表项的 IEP 位
  约束。
- 读/取指在 Storage Key 不匹配但 Fetch-Protection=0 时允许；写必须
  匹配 ACC。PSW Key 0 绕过 Storage Key 检查，但不绕过 DAT-Protection
  或低地址保护。
