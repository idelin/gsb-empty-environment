# openexr_guard — OpenEXR 静态安全检测库

面向视觉内容安全审核管线的 OpenEXR（`.exr`，High Dynamic Range）前置静态
检测库。纯 C++17 标准库实现，**不链接、不调用 OpenEXR，也不解压像素数据**，
只解析文件结构（魔数/版本字、Header 属性表、各 part 的 Chunk Offset Table、
Scanline/Tile 块头），因此可安全处理不可信上传，用于在进入真实解码器之前
阻断属性表投毒、窗口整数溢出、偏移表重叠与解压内存放大等攻击面。

## 检测能力

| 阶段 | 检测项 | 结论级别 |
| --- | --- | --- |
| 魔数/版本 | 魔数 `76 2F 31 01`（LE `0x01312F76`）校验；文件过短 | Error |
| 魔数/版本 | 格式版本号（低 8 位，当前为 2）、保留/未知标志位（bit 8 等） | Error / 可配 Warning |
| 标志冲突 | `MULTI_PART(0x1000)` 与单部件帧结构不一致（缺额外 NUL、伪头部、缺 `name`）；flag 清除却出现多部件帧 | Error |
| 标志冲突 | `DEEP_DATA(0x2000)` 与 part `type=deepscanline/deeptile` 双向一致性；`TILED(0x200)` 与 scanline/tiled 结构矛盾；`NON_IMAGE(0x800)` 必需 `chunkCount`；多部件重名 | Error |
| Header | 属性名/类型 NUL 终止、属性表结束 NUL、多部件头部组件额外终止 NUL | Error |
| Header | 重复属性（同名属性二次出现）拦截 | Error |
| Header | 属性声明长度为负、声明长度超出文件剩余字节 | Error |
| Header | 必需属性（`channels`/`compression`/`dataWindow`/`displayWindow`， tiled 还需 `tiles`，多部件还需 `name`/`chunkCount`）缺失或值尺寸错误 | Error |
| Header | `chlist` 像素类型/采样因子非法、重复通道、未知压缩码、非法 tiledesc/lineOrder、长属性名缺 `LONG_NAMES` 标志 | Error/Warning |
| 窗口几何 | `dataWindow`/`displayWindow` 坐标倒置；跨度与像素面积乘法溢出（`INT_MIN..INT_MAX` 得 2^32×2^32） | Error |
| 窗口几何 | 像素总数超过策略上限；dataWindow 越出 displayWindow | Error / Warning |
| 偏移表 | 表本身截断、`chunkCount` 为负/超限、表项数溢出 | Error |
| 偏移表 | 偏移越出 EOF、偏移指入 Header/偏移表区域 | Error |
| 偏移表 | 相邻偏移逆序（`OffsetTableReversed`；`DECREASING_Y` 合法逆序降为 Warning）、重复偏移 | Error/Warning |
| 偏移表 | 全部 chunk 区间（起点+块头+声明数据长度）两两重叠检测 | Error |
| 块头 | 块头截断、`dataSize` 为负、块数据区间越界；多部件块首 part 号与所属表不一致 | Error |
| 块头 | Scanline `y` 越出 dataWindow、表项索引与坐标序列不匹配 | Warning（告警） |
| 块头 | Tile `tx/ty/levelX/levelY` 越出 tiledesc 推导出的网格/层级、序列不匹配 | Warning（告警） |
| 解压放大 | 由窗口/瓦片几何与通道布局推导单块未压缩字节上界，超过 `maxChunkUncompressedBytes` 即告警；未压缩（compression=0）块声明尺寸与几何不一致 | Warning |
| 策略 | 文件大小、像素数、块数、属性数、part 数、findings 总数均有可配上限，防止检测器自身被放大 | Error |

所有算术均使用 64 位并做溢出检查；所有读取经边界检查的 `ByteReader`；
诊断条目有上限（默认 4096），畸形文件不会拖垮审核进程。

## 目录结构

```
include/openexr_guard/openexr_guard.hpp   # 公共 API（Config/Report/scan*）
src/exr_internal.hpp                      # 格式常量、边界读取器、几何工具
src/exr_scanner.cpp                       # 全部解析与检测逻辑
src/openexr_guard.cpp                      # Report 方法、code 名称、scanFile
tools/exr_guard_cli.cpp                   # 命令行扫描器（文本/JSON，退出码）
tools/gen_samples.cpp                     # 生成合法/畸形 .exr 语料
tools/fuzz_scan.cpp                        # 确定性变异模糊驱动（健壮性验证）
tests/test_framework.hpp                   # 零依赖迷你测试框架
tests/exr_sample_builder.hpp               # 测试用 EXR 字节构造器
tests/test_*.cpp                           # 53 个单元测试 / 199 项断言
tests/data/*.exr                           # 生成的 4 合法 + 14 畸形夹具
```

## 构建与测试

需要 CMake ≥ 3.16 与支持 C++17 的编译器（macOS 上使用 Command Line Tools
clang；`CMakeLists.txt` 会自动规避 `/usr/bin/ar` 的 xcode-select 垫片）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# 仅运行单元测试
./build/openexr_guard_tests

# 重新生成 tests/data 与 build/generated_samples 语料
./build/gen_exr_samples tests/data
```

CTest 包含：单元测试、语料生成、CLI 对合法单部件/瓦片/多部件样本的
ACCEPT 校验，以及对重叠偏移表/坏魔数畸形样本的非零退出校验。

## 嵌入审核管线

```cpp
#include <openexr_guard/openexr_guard.hpp>

openexr_guard::Config config;          // 可调策略上限
config.maxPixelCount = 256ull << 20;  // 例如收紧到 2.56 亿像素
config.maxChunkUncompressedBytes = 32ull << 20;

// data/size 可来自已读入内存的上传缓冲或 mmap
openexr_guard::Report report =
    openexr_guard::scanBytes(data, size, config);

if (!report.accepted()) {              // 存在 Error 级发现 -> 前置阻断
    for (const auto& f : report.findings) {
        if (f.severity == openexr_guard::Severity::Error) {
            auditLog(f.code, f.message, f.offset, f.partIndex);
        }
    }
    rejectUpload();
} else if (report.hasWarnings()) {     // 仅告警：可记录/人工复核/严格模式拦截
    flagForReview(report);
}
```

也可直接扫描磁盘文件：

```cpp
auto report = openexr_guard::scanFile("/tmp/upload.exr");
```

## 命令行

```bash
./build/exr_guard_cli [--strict] [--json] \
    [--max-file-size N] [--max-pixels N] [--max-chunk-bytes N] \
    [--max-chunks N] file.exr [more.exr ...]
```

退出码：`0` 无 Error（默认允许 Warning）；`1` 存在 Error，或 `--strict`
下存在 Warning；`2` 用法/IO 错误。`--json` 输出结构化结果，便于管线采集。

## 样本覆盖

`tests/data/` 与单元测试内联构造覆盖：

- 合法：单部件 Scanline（含负坐标窗口）、单部件 One-Level Tile、
  双部件 Multi-part（Scanline + Tile，含 `name`/`chunkCount` 与 part 前缀块）、
  合法 `DECREASING_Y` 逆序偏移布局（仅 Warning）。
- 畸形：坏魔数、版本号/保留标志、Multi/Deep/Tiled 标志与结构冲突、
  属性名/类型未 NUL 终止、负/越界声明长度、重复属性/重复 part 名、
  窗口倒置与 int32 全范围面积溢出、策略像素上限、偏移越界/指入表区/逆序/
  重复/重叠、表截断与负 `chunkCount`、块头截断/负尺寸/数据越界、
  part 号错配、Scanline/Tile 坐标越界、超大几何解压放大等。

## 验证记录

- 常规构建（`-Wall -Wextra -Wpedantic -Wshadow`）所有翻译单元零警告。
- 单元测试：53 个用例、199 项检查全部通过；`ctest` 7/7 通过。
- 使用 `AddressSanitizer + UndefinedBehaviorSanitizer` 构建运行全部测试
  与 CLI 扫描，无内存/未定义行为报告。
- 对 18 个种子样本执行 50,000 次随机变异（翻转/截断/插入/覆写）扫描，
  ASan/UBSan 下无崩溃、无越界。

## 格式依据

遵循 OpenEXR 文件布局：魔数 4 字节小端 `0x01312F76`；版本字低 8 位为
格式版本（2），标志位 `TILED=0x200`、`LONG_NAMES=0x400`、
`NON_IMAGE=0x800`、`MULTI_PART=0x1000`、`DEEP_DATA=0x2000`；Header 为
`name\0 type\0 int32 size value...` 属性序列并以空名 NUL 结束，多部件
头部组件另有一个额外 NUL；随后各 part 连续存放 `chunkCount` 个 uint64
绝对偏移表；Scanline 块头为 `[part i32] y i32 dataSize i32 data`，
Tile 块头为 `[part i32] tileX tileY levelX levelY i32 dataSize i32 data`。
本库只做静态结构检测，不替代完整解码器的纵深防御。
