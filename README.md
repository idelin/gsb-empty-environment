# dotnet_audit — .NET PE 静态安全准入审计库

一个可嵌入的 C++17 静态库，在放行 .NET PE32/PE32+ 程序集前对
`IMAGE_COR20_HEADER`、ECMA-335 `BSJB` 元数据流布局、`#~` 压缩元数据表与堆
索引、以及 StrongName 强名称签名目录执行静态安全审计。零第三方依赖，SHA-256
为自行实现。

## 审计能力

### 1. PE / COR20 / BSJB 防重叠核验

- DOS 头 `0x5A4D`、`PE\0\0`、OptionalHeader Magic（PE32 `0x010B` /
  PE32+ `0x020B`）。
- 构建节表 RVA→File 映射，64 位回绕检测，节区物理/虚拟区间两两重叠拦截。
- DataDirectory[14]（CLR Runtime Header）定位，`IMAGE_COR20_HEADER` 必须位于
  只读节、`cb == 72`，`MetaData` 区间完整落于单节。
- BSJB 根头（魔数 `0x424A5342`）、4 字节对齐且 NUL 终止的 `Version`、全部
  Streams 流头（`Offset`/`Size`/≤32 字节 4 字节对齐 ASCII 名）。
- 拦截重复流名、`#~` 与 `#-` 双流混淆、流越界/64 位回绕、任意两条流物理重叠。

### 2. `#~` 表布局与堆索引越界审计

- 24 字节流头：`MajorVersion==2`、`MinorVersion==0`、`HeapSizes` 低 3 位决定
  `#Strings`/`#GUID`/`#Blob` 索引宽（2/4 字节）、`Valid`/`Sorted` 掩码与行数。
- `Module(0x00)` 恰好 1 行、`Assembly(0x20)` 至多 1 行；精确计算全部 45 张
  ECMA-335 表行宽，校验总长度与 `#~` 尺寸严格一致（无溢出、无尾随字节）。
- 逐行核验 `#Strings` 偏移在堆内且 NUL 终止、`#GUID` 1-based 索引不越界、
  `#Blob` 偏移的 ECMA-335 压缩无符号整数（1/2/4 字节）严格解码且载荷完整。
  拒绝非规范压缩编码（防止解析器视图分歧与越界读）。

### 3. StrongName 旁路与纯托管策略

- `COMIMAGE_FLAGS_STRONGNAMESIGNED (0x08)` 置位或策略要求强名称时，校验
  StrongName RVA/Size（策略下限 128 字节）、只读节归属、与 PE 头/COR20/BSJB
  零重叠，并拒绝全零延迟签名槽位冒充已签名。
- 解析 `Assembly.PublicKey` Blob，要求非空，计算 SHA-256 并可与策略白名单比对。
- 纯托管策略下拦截 `ILONLY (0x01)` 被清除或 `NATIVE_ENTRYPOINT (0x10)` 置位。

## 目录结构

```
include/dotnet_audit/dotnet_audit.hpp          公共 API
include/dotnet_audit/detail/compressed_int.hpp ECMA-335 压缩整数解码
include/dotnet_audit/detail/table_schema.hpp   编码索引/目标表定义
include/dotnet_audit/detail/table_layout.hpp   45 张表的列布局
src/                                           库实现（PE/元数据/策略/SHA-256）
tests/                                         合成 PE 夹具与单元测试
```

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

编译选项对库与测试统一施加 `-std=c++17 -Wall -Wextra -Wconversion -Werror`
（MSVC 下为 `/W4 /WX /permissive-`），要求零告警。

## 使用示例

```cpp
#include "dotnet_audit/dotnet_audit.hpp"

dotnet_audit::AuditPolicy policy;
policy.require_strong_name = true;
policy.require_il_only = true;

dotnet_audit::AuditReport report =
    dotnet_audit::audit_assembly(image_bytes, image_size, policy);

if (!report.ok()) {
    for (const auto& f : report.findings) {
        // f.code / f.message 给出阻断原因
    }
}
```

## 测试覆盖的攻防场景

- 合法强名称 PE32+ 与 PE32 程序集全量通过、4 字节宽堆索引通过。
- `#Strings` 与 `#Blob` 流物理区间重叠、`#~`/`#-` 双流。
- `MethodDef` 名称 `#Strings` 索引越界、字符串缺失 NUL。
- `#Blob` 压缩长度越出流尾、`#Blob` 索引越界、非规范压缩整数。
- 全零 StrongName 延迟签名伪装、签名尺寸不足、签名与元数据重叠。
- `ILONLY` 清除、`NATIVE_ENTRYPOINT` 置位、PublicKey 白名单不匹配。
- 节区重叠、畸形 MZ/PE/BSJB 魔数、`cb != 72`、`#~` 尾随字节、流越界。
- SHA-256 三个标准向量（空串、`abc`、百万 `a`）。
