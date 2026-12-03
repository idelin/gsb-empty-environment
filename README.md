# SfntGuard

`SfntGuard` 是面向浏览器/排版引擎字体准入管线的 C++17 静态检测组件。它只依赖 C++
标准库，不执行或渲染字体，并以返回值而非异常表示字体格式问题。调用方在把不可信
OpenType/TrueType 字体交给光栅化模块前调用 `analyze_sfnt`，按返回问题列表决定拒绝。

## 公开接口

主头文件为 `include/sfnt_guard.h`，也可直接包含
`include/sfntguard/sfnt_guard.h`。类型同时位于 `sfntguard` 命名空间并提供全局别名。

```cpp
#include "sfnt_guard.h"

struct SfntGuardConfig {
    std::size_t maxFileSize;
    std::size_t maxTables;
    std::size_t maxIssues;
    std::size_t maxCffStackDepth;      // 宿主硬上限，默认 513
    std::size_t maxCffCallDepth;       // 子程序调用深度上限
    std::size_t maxCffIndexEntries;
    std::size_t maxCffOperations;
    std::size_t maxGlyphComponentDepth;
    bool verifyTableChecksums;
    bool verifyFontChecksum;
    bool requireRequiredTables;
};

struct SfntIssue {
    SfntIssueCode code;
    SfntIssueSeverity severity;
    std::uint64_t offset;              // 文件内绝对字节偏移
    std::uint32_t tableTag;            // 4 字节 Tag，非表级问题为 0
    std::string message;
};

SfntAnalysisResult analyze_sfnt(
    const std::uint8_t* data, std::size_t size,
    const SfntGuardConfig& config = {});
SfntAnalysisResult analyze_sfnt(
    const std::vector<std::uint8_t>& font,
    const SfntGuardConfig& config = {});
```

`SfntAnalysisResult` 是 `std::vector<SfntIssue>`。空结果表示通过；任一
`Error` 级问题都应拒绝加载。`has_errors(result)` 可直接用于准入判断。

```cpp
const auto issues = analyze_sfnt(fontBytes);
if (has_errors(issues)) {
    for (const auto& issue : issues) {
        // 记录 issue.code、issue.offset、issue.tableTag、issue.message
    }
    return Reject;
}
```

## 检测范围

- **SFNT 目录**：验证 `sfntVersion`、`numTables`、搜索参数一致性、目录边界、
  Tag 严格升序且无重复、表偏移 4 字节对齐、表区间不越界且互不重叠。
- **校验和**：逐表计算 32 位大端累加和；`head` 按规范将
  `checksumAdjustment` 清零后计算。全文件校验和必须为 `0xB1B0AFBA`，并核对
  `head.checksumAdjustment`。
- **TrueType 轮廓**：解析 `head.indexToLocFormat`、`maxp.numGlyphs`/
  `maxComponentDepth`、`loca` 单调偏移及 `glyf` 复合组件。使用显式栈三色 DFS
  检测自环、互指环、非法组件索引和超深组件链。
- **CFF2**：解析 CFF2 头、Top/Private/Font DICT、Global/Local Subr INDEX、
  CharStrings INDEX、FDArray 与 FDSelect（format 0/3/4）。INDEX 使用 32 位
  `count`，强制 `offSize` 为 1..4、首偏移为 1、偏移单调且边界安全。
- **CharString**：静态模拟抽象栈，支持 1/2/3/5 字节数字、`12 xx` 扩展算子、
  `blend`、`vsindex`、`callsubr`/`callgsubr`。检测压栈超限、弹栈下溢、非法
  子程序索引、调用环及调用深度炸弹。

所有偏移相加均先做边界/溢出检查；CFF2 和字形遍历使用显式向量栈，不依赖宿主
原生调用栈。达到 `maxIssues` 后会追加一个 `TooManyIssues` 警告并停止记录更多
问题，避免恶意输入放大日志内存。

## 构建与测试

```sh
cmake -S . -B build -DSFNTGUARD_BUILD_TESTS=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

测试集在内存中构造合法 TrueType/CFF2 字体及恶意变体，覆盖表重叠、表校验和
失配、搜索参数错误、`loca` 非单调、复合字形环/超深组件、CFF2 INDEX 损坏、
操作数栈上溢/下溢、局部子程序环和合法局部子程序调用。

## 当前边界

组件针对单个 SFNT 字体，不解析 TTC/OTC 集合；`CFF `（版本 1）轮廓只做表存在性
识别，不做 CharString 审计。CFF2 的 variation store 数值不会参与堆栈形状计算，
`blend` 的栈效应由实际操作数结构静态推断。
