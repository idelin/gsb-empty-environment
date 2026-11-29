# lnk_audit

`lnk_audit` 是一个零第三方依赖的 C++17 静态库，用于在邮件网关、终端防护或附件预处理流水线中，对 Windows `.lnk`（MS-SHLLINK）文件执行放行前的静态安全审计。

库不执行、不加载也不解释快捷方式，只做字节级结构校验和路径语义交叉分析。

## 接口

```cpp
#include "lnk_audit/lnk_audit.hpp"

std::vector<std::uint8_t> bytes = LoadAttachment();
lnk_audit::AuditResult result = lnk_audit::audit(bytes);

if (!result.ok()) {
    for (const auto& finding : result.findings) {
        // finding.code, finding.offset, finding.length, finding.message
    }
}
```

`AuditResult::ok()` 仅在没有任何 finding 时为真。所有发现目前都是阻断级错误；可通过 `has(code)` 或 `first(code)` 定位具体攻击面，`to_string(code)` 返回稳定的大写诊断名。

可通过 `AuditOptions::obfuscation_prefix_threshold` 调整 StringData 前导空白/控制字符阈值，默认 `64`；设为 `0` 可关闭该启发式检查。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

目标 `lnk_audit` / `lnk_audit::lnk_audit` 以 C++17 静态库形式提供，公开头文件位于 `include/`。库和测试均以 `-Wall -Wextra -Wconversion -Werror` 构建。

也可安装到自定义前缀：

```sh
cmake --install build --prefix /opt/lnk_audit
```

## 审计覆盖

- `ShellLinkHeader`：固定 76 字节、`HeaderSize == 0x4C`、混合端序 CLSID、`Reserved1/2/3` 全零。
- `LinkTargetIDList`：`IDListSize` 边界、连续 `ItemID`、每项 `ItemIDSize >= 2`、严格的 `0x0000` 终止项与无尾随字节。
- `LinkInfo`：`LinkInfoSize`、`LinkInfoHeaderSize` 合法形态（`0x1C` 或 `>= 0x24`），全部 32 位偏移使用 64 位游标核验以避免回绕；VolumeID、LocalBasePath、CommonNetworkRelativeLink、CommonPathSuffix 及可选 Unicode 副本均做范围与 NUL 终止校验。
- `StringData`：按 `LinkFlags` 顺序解析五个字段，依据 `IsUnicode` 精确计算 UTF-16LE/单字节长度；检测长度越界、内嵌 NUL 截断、以及前导大量空白/控制字符的视觉隐藏。
- `ExtraData`：顺序遍历块，强制 4 字节全零终止块；校验 Environment、Tracker、Darwin、IconEnvironment、Console、ConsoleFE、SpecialFolder、KnownFolder 的固定长度，以及 Shim/VistaIDList 的最小长度；拒绝重复签名、短块、截断块和越过文件的长度。
- 环境路径劫持：比较 `LinkInfo` 目标、`RELATIVE_PATH` 与 `EnvironmentVariableDataBlock` 的 ANSI/Unicode 目标；检测 UNC、`%COMSPEC%`、冲突目标中的可执行扩展名，以及 ANSI/Unicode 双视图不一致。
- Overlay Smuggling：终止块后任何未解析字节均报告 `OVERLAY_PAYLOAD_DETECTED`，finding 的 `offset` 指向终止块之后的第一个字节，`length` 为隐藏尾部长度；缺失终止块则报告 `EXTRA_DATA_MISSING_TERMINATOR`。

## 行为说明

- StringData 按 MS-SHLLINK 定义不带 NUL 终止符；解析器不会额外消费终止字节。
- `LinkInfo` 内的字符串字段与 ExtraData 固定宽度字符串字段要求 NUL 或 UTF-16 NUL 终止。
- 路径比较按 Windows 语义做 ASCII 大小写折叠、`/` 与 `\` 归一化，并去除首尾空白；未展开的环境变量只参与危险标记与 basename 冲突判断，避免把合法的 `%USERPROFILE%` 目标误判为绝对路径冲突。
- `ExtraData` 参数块按 `BlockSize` 字节步进；任何 `BlockSize < 8` 的非零块、非终止短块或超出文件的块都会被拒绝。

## 测试样例

`tests/lnk_audit_tests.cpp` 在内存中构造合法 `.lnk`（包含 IDList、`0x1C`/`0x24` LinkInfo、网络 LinkInfo、Unicode StringData、Tracker 与 Environment 块），并对以下攻击面做单点变异回归：

- 非法 CLSID、截断 IDList、IDList 尾随字节、LinkInfo 偏移越界；
- `COMMAND_LINE_ARGUMENTS` 前导 64 个空格混淆、内嵌 NUL、StringData 越界；
- ExtraData 固定长度错误、物理越界、非零短块、重复环境块；
- Environment 目标与 LinkInfo 冲突（UNC 与可执行载荷）；
- ANSI/Unicode 双视图失配；
- `%COMSPEC%` 劫持目标；
- 终止块后 7 字节隐藏尾载荷及缺失终止块。
