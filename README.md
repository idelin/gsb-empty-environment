# dicom_guard — DICOM Part 10 安全扫描静态库

纯 C++17 标准库实现、零外部依赖的 DICOM Part 10 二进制归档安全网关检测库。
面向不可信输入，在有界缓冲区上完成结构解析与畸形结构扫描，可作为静态库嵌入
医疗影像归档入库网关。

## 能力范围

- 校验 128 字节导言与偏移 128 处的 `DICM` 魔数，拒绝过短/魔数错误文件。
- 解析 `0002` 组文件元信息（显式 VR、小端）：SOP Class/Instance UID、
  Transfer Syntax UID、`(0002,0000)` 组长度一致性。
- 依据传输语法 UID 动态切换：隐式 VR 小端（`1.2.840.10008.1.2`）、
  显式 VR 小端（`1.2.840.10008.1.2.1`）、显式 VR 大端（`...1.2.2`）、
  封装传输语法（`...1.2.4.*`、RLE 等）；DEFLATE 语法无法无依赖解压时 fail-closed。
- 逐项校验数据元素标签严格单调序；长长度 VR（`OB/OD/OF/OL/OV/OW/SQ/SV/UC/UN/UR/UT/UV`）
  的两字节保留位必须为零；所有已定义长度必须为偶数对齐。
- 所有长度/偏移读取均经溢出安全的边界检查，长度字段超出剩余窗口即判
  `LENGTH_EXCEEDS_BUFFER`，解析器绝不越界读。
- 未定义长度 `0xFFFFFFFF` 的 SQ 与 `Item (FFFE,E000)`：递归解析 Item/定界符，
  限制嵌套深度与 Item 总数，检出深层嵌套炸弹、缺失 Sequence/Item 定界符的截断。
- 封装像素数据 `(7FE0,0010)`：解析 Basic Offset Table（BOT），校验 4 字节对齐、
  u32 偏移的 32 位回绕、偏移越界、偏移非严格递增/重复重叠、偏移未指向 Fragment
  Item Tag 或落入片段内部。
- 私有标签：校验 Private Creator `(gggg,00xx)` 长度（LO ≤ 64）畸形膨胀、
  私有数据块 `(gggg,xxyy)` 是否存在对应 Creator 声明。

## 目录结构

```
include/dicom_guard/dicom_guard.hpp   公共 API（ScanResult/Finding/Options）
src/dicom_guard.cpp                   解析器与检测引擎实现（单翻译单元）
tests/dicom_builder.hpp               合规影像与全部攻击样本的字节构造器
tests/test_framework.hpp              零依赖微型测试框架
tests/test_dicom_guard.cpp            单元测试（合规样本 + 各攻击检出 + 模糊冒烟）
tools/dicom_scan.cpp                  命令行扫描器
tools/make_samples.cpp                生成 5 个合规 + 16 个攻击 .dcm 样本
CMakeLists.txt                        静态库 / 测试 / 工具构建
```

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

测试可执行文件：`build/bin/dicom_guard_tests`（也可直接运行查看逐条用例）。

生成可手工验证的样本文件：

```bash
cmake --build build --target generate_samples
# 产物位于 build/samples/，或自行运行：
build/bin/dicom_make_samples ./dicom-samples
```

命令行扫描：

```bash
build/bin/dicom-scan build/samples/04_compliant_bot.dcm
build/bin/dicom-scan build/samples/16_attack_deep_sq_bomb.dcm
build/bin/dicom-scan --max-depth 128 some.dcm
```

退出码：`0` 全部文件无 High/Critical 发现（ACCEPTED）；`1` 存在阻断发现或扫描未完成；
`2` 参数错误。

## 嵌入用法

```cpp
#include "dicom_guard/dicom_guard.hpp"

dicom_guard::Options options;            // 可调深度/Item 上限与检查开关
dicom_guard::ScanResult result = dicom_guard::scan(bytes, options);

if (result.blocked) {                    // 任一 High/Critical 发现
    for (const auto& f : result.findings) {
        // f.code / f.severity / f.group / f.element / f.offset / f.message
    }
    rejectIngest(result.report());
}
```

也可直接 `dicom_guard::scanFile(path, options)`。静态库目标 `dicom_guard`
通过 CMake `target_link_libraries(host PRIVATE dicom_guard)` 引入，
公共头目录为 `include/`，仅依赖 C++17 标准库。

## 检出码一览

`BAD_PREAMBLE_MAGIC`、`FILE_TOO_SHORT`、`LENGTH_EXCEEDS_BUFFER`、
`ODD_VALUE_LENGTH`、`VR_RESERVED_BITS_NON_ZERO`、`TAG_ORDER_VIOLATION`、
`META_GROUP_LENGTH_MISMATCH`、`MISSING/UNKNOWN/UNSUPPORTED_TRANSFER_SYNTAX`、
`UNDEFINED_SEQUENCE_MISSING_DELIMITER`、`UNDEFINED_ITEM_MISSING_DELIMITER`、
`NESTING_DEPTH_EXCEEDED`、`ITEM_LENGTH_EXCEEDS_BUFFER`、`ITEM_COUNT_EXCEEDED`、
`BOT_LENGTH_NOT_MULTIPLE_OF_4`、`BOT_OFFSET_WRAP_AROUND`、
`BOT_OFFSET_OUT_OF_BOUNDS`、`BOT_OFFSET_OVERLAP`、`BOT_TARGET_NOT_FRAGMENT`、
`PRIVATE_TAG_INFLATION`、`PRIVATE_TAG_UNDECLARED_BLOCK` 等。

所有攻击样本均在 `tests/test_dicom_guard.cpp` 中断言对应检出码，
并对随机/截断输入执行不崩溃冒烟测试。
