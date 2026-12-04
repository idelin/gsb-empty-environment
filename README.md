# xz_audit — 可嵌入的 C++17 `.xz` 预解压安全审计库

面向固件 / 软件包安全接入网关的**纯标准库** C++17 静态库。它在调用真正的
解压库之前，对 `.xz` 容器做完整的**结构完整性校验**与**解压炸弹审计**：
不做任何解压，只解析容器字节、核对 CRC 与 Index 双向一致性、执行过滤器链与
尺寸/膨胀比策略，从而在恶意载荷进入解压通道之前将其拦截。

- 语言标准：C++17（仅使用标准库，无第三方依赖）
- 构建系统：CMake ≥ 3.16，产物为静态库 `xz_audit`
- 内置算法：IEEE CRC-32、CRC-64-ECMA-182（CRC-64-XZ）
- 附带零依赖单元测试（32 个用例 / 426 项断言）与真实 liblzma 生成的 golden 样本

## 检测能力一览

| 类别 | 校验内容 | 主要错误码 |
| --- | --- | --- |
| Stream Header | 6 字节魔数 `FD 37 7A 58 5A 00`；2 字节 Stream Flags 保留零位与校验类型（0/1/4/10）；Flags 的 CRC-32 | `BadMagic` `BadStreamFlagsReserved` `UnsupportedCheckType` `HeaderCrcMismatch` |
| Stream Footer | 12 字节；Footer CRC-32（按规范覆盖 Backward Size + Stream Flags 共 6 字节，魔数 `59 5A` 单独校验）；Backward Size 与实际 Index 长度一致；头尾 Flags 逐字节一致 | `FooterCrcMismatch` `BadMagic` `BackwardSizeMismatch` `StreamFlagsMismatch` |
| VLI | 精确实现 1–9 字节 LEB128 变长整数；拦截截断、超过 9 字节 / 63 位溢出、非最短（非规范）编码 | `VliTruncated` `VliOverflow` `VliNonCanonical` |
| Block Header | Size 码合法区间 `[0x01,0xFF]` 与 `(code+1)*4` 长度；Header CRC-32；Flags 保留位；过滤器数量 1–4；可选 Compressed/Uncompressed Size 的 VLI 与 64 位回绕/越界 | `BadBlockHeaderSize` `BlockHeaderCrcMismatch` `BadBlockHeaderFlags` `FilterCountInvalid` `Vli*` `OptionalSizeOverflow` |
| 过滤器链 | LZMA2（`0x21`）必须位于链末；LZMA2 属性必须为 1 字节字典编码且取值 `≤ 40`；过滤器属性边界检查 | `Lzma2NotLast` `BadLzma2Properties` `FilterTruncated` `UnsupportedFilterChain` |
| Block 边界/填充 | 用 LZMA2 分帧遍历（或 Header 可选 Compressed Size）得到**实际**压缩长度；4 字节对齐 Block Padding 必须全零；Check 字段按校验类型定位 | `MalformedLzma2Stream` `BlockPaddingNonZero` `BlockSizeMismatch` `Truncated` |
| Index 双向核对 | Index 指示符、记录计数、每条 `Unpadded Size` / `Uncompressed Size`、Index Padding 全零、Index CRC-32；Block 实际 `H+C+Check` 与 Index 记录逐项核对；Block 数量与计数一致；Block Header 可选尺寸与 Index 核对；步长链接到下一 Block/Index | `IndexCrcMismatch` `IndexPaddingNonZero` `IndexCountMismatch` `IndexRecordMismatch` |
| 多流 / 走私 | 顺序解析拼接的多个 Stream；Stream Padding 必须全零且长度为 4 的倍数（允许文件尾填充）；首流之后的非 xz 字节判定为尾随走私；`max_streams` / 禁多流策略 | `StreamPaddingInvalid` `TrailingData` `TooManyStreams` |
| 解压炸弹 | 单 Block 与全文件的未压缩绝对上限；单块 / 总体膨胀比整数精确判定（不做乘法、无溢出）；输入大小上限；Block/Stream 数量上限 | `UncompressedLimitExceeded` `ExpansionRatioExceeded` `InputTooLarge` `TooManyBlocks` |

> 说明：库不解压数据，因此不验证 Block Check（CRC32/CRC64/SHA256 是对
> **未压缩**数据的校验，属于后续解压库的职责）。库内置的 CRC-32/CRC-64
> 既用于容器各字段校验，也作为公开原语供接入方复用；测试构造器用它们生成
> 与 liblzma 互操作的合法 Block Check。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

构建产物：

- `build/libxz_audit.a`：可嵌入静态库（公开头位于 `include/xz_audit/`）
- `build/xz-audit`：命令行审计工具
- `build/tests/xz_audit_tests`：单元测试二进制

可选开关：

- `-DXZ_AUDIT_BUILD_TESTS=OFF`：不构建测试
- `-DXZ_AUDIT_BUILD_CLI=OFF`：不构建 CLI
- `-DXZ_AUDIT_SANITIZE=ON`：用 AddressSanitizer + UndefinedBehaviorSanitizer
  构建库与测试（已在 macOS/arm64 + AppleClang 下验证干净）

> 极简 macOS Command Line Tools 环境（`xcode-select` 未指向有效开发者目录）下，
> `/usr/bin/ar` 是会失败的 xcode-select shim。CMake 已在 `APPLE` 且存在
> `/Library/Developer/CommandLineTools/usr/bin/ar` 时自动改用真实工具；
> 也可显式 `export PATH=/Library/Developer/CommandLineTools/usr/bin:$PATH`。

### 命令行用法

```bash
./build/xz-audit firmware.xz package.tar.xz
echo $?   # 0=全部接受；3=存在拒绝；2=用法/IO 错误

# 网关收紧策略示例：单块膨胀比超过 100 即拒绝
./build/xz-audit --max-block-ratio 100 --max-streams 1 firmware.xz
```

支持的策略参数：`--max-input-bytes`、`--max-streams`、`--no-multi-stream`、
`--max-block-uncompressed`、`--max-total-uncompressed`、
`--max-block-ratio`、`--max-total-ratio`。输出包含 `ACCEPT/REJECT`、
错误码、偏移、原因以及 Stream/Block/尺寸摘要。

## 嵌入 API 示例

```cpp
#include "xz_audit/xz_audit.hpp"

using namespace xz_audit;

Limits limits;                 // 默认策略（可按网关画像收紧）
limits.max_block_expansion_ratio = 200;
limits.max_streams = 1;       // 固件镜像只允许单 Stream

Auditor auditor(limits);        // 可复用；const audit() 线程安全
AuditResult result = auditor.audit(data_ptr, data_len);

if (!result) {
    // result.code / result.message / result.error_offset / result.findings
    gateway_reject(error_code_name(result.code), result.error_offset);
    return; // 不要调用解压库
}

// result.streams[i].blocks[j] 含过滤器、实际压缩长度、Index 记录等明细
call_decompressor(data_ptr, data_len); // 结构与炸弹审计已通过
```

也可使用一次性便捷函数 `xz_audit::audit_xz(ptr, len, limits)` 与
`xz_audit::audit_file(path, limits)`。

CRC / VLI 原语：

```cpp
#include "xz_audit/crc.hpp"
#include "xz_audit/vli.hpp"

uint32_t c32 = xz_audit::crc32_ieee(buf, len);          // 向量: "123456789" -> 0xCBF43926
uint64_t c64 = xz_audit::crc64_ecma(buf, len);         // 向量: "123456789" -> 0x995DC9BBDF1939FA

uint64_t value; std::size_t used;
VliStatus st = xz_audit::decode_vli(p, avail, value, used);
```

## 目录结构

```
include/xz_audit/xz_audit.hpp  公共 API（Auditor / Limits / AuditResult / 错误码）
include/xz_audit/crc.hpp        CRC-32 / CRC-64-ECMA（含流式接口）
include/xz_audit/vli.hpp        VLI 解码/编码
src/crc.cpp                     CRC 表驱动实现
src/vli.cpp                     VLI 实现（规范编码 + 溢出/截断拦截）
src/lzma2.cpp                   LZMA2 分帧遍历（仅求压缩长度，不解压）
src/xz_audit.cpp                Stream/Block/Index/Footer 解析与策略核对
apps/xz_audit_cli.cpp           命令行工具
tests/                          零依赖测试框架、规格正确的样本构造器、全部用例
tests/fixtures/golden/          真实 liblzma 5.4.3 生成的合法样本（含多流/填充/SHA256/3MiB 多块）
```

## 测试覆盖

- `test_crc.cpp`：CRC-32/CRC-64 标准向量、流式一致性、与真实字段字节序核对。
- `test_vli.cpp`：0 至 2^63-1 的 1–9 字节往返、真实样本编码、截断/10 字节溢出/
  非最短编码拒绝。
- `test_valid_streams.cpp`：none/CRC32/CRC64 三种校验；空/1/…/131072 字节载荷
  （覆盖 LZMA2 多 uncompressed chunk）；多 Block；Block Header 可选尺寸；
  拼接多流与 0/4/8/12/64 字节 Stream Padding；单流策略；输入大小上限。
- `test_golden.cpp`：对仓库内真实 liblzma 样本逐一验收并核对 Stream/Block/
  未压缩尺寸与校验类型。
- `test_malformed.cpp`：空/截断、魔数、保留位、未知校验类型、三类 CRC 损坏、
  Footer 魔数/Flags 不一致/Backward Size 伪造、Index CRC/填充/记录/计数伪造
  （双向）、VLI 各类畸形、Block Size/Flags/CRC、过滤器数量与链序、LZMA2
  属性字典、超大可选长度、Block 填充非零、Stream Padding 对齐、尾随走私、
  截断扫描与 120 次随机变异安全扫描、炸弹比值/绝对上限、`audit_file`。

## 格式依据

实现对照官方 *`.xz` File Format* 规范：Stream Header/Footer 布局与 CRC 范围、
VLI 的 63 位 / 9 字节限制与唯一规范编码、Block Header Flags 位域
（bits 0–1 过滤器数-1，bits 2–5 保留，bit 6 有 Compressed Size，
bit 7 有 Uncompressed Size）、Index `Unpadded Size = Block Header +
Compressed Data + Check`（不含 Block Padding，步长按 4 字节向上取整）、
Block/Stream Padding 规则与拼接多流语义。Golden 样本同时被系统 liblzma
5.4.3 完整解码到 `LZMA_STREAM_END`，保证解析行为与参考实现一致。
