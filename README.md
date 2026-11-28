# lnk_audit

`lnk_audit` 是一个零第三方依赖的 C++17 静态库，用于离线解析 MS-SHLLINK
二进制 `.lnk` 文件，并对 NTLM 凭证窃取、远程图标/共享、解释器调用、参数
UI 截断隐藏、双面欺骗和尾部 Polyglot 走私进行安全审计。

## 构建

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标为 `lnk_audit`，CMake 使用别名 `lnk_audit::lnk_audit`。公开头文件位于
`include/lnk_audit/lnk_audit.h`。库和测试均以
`-Wall -Wextra -Wconversion -Werror` 编译。

## 快速使用

```cpp
#include "lnk_audit/lnk_audit.h"

#include <fstream>
#include <iterator>
#include <vector>

std::ifstream input("sample.lnk", std::ios::binary);
std::vector<std::uint8_t> bytes(
    std::istreambuf_iterator<char>(input),
    std::istreambuf_iterator<char>());

lnk_audit::AnalysisResult result = lnk_audit::Analyze(bytes);
if (result.should_block()) {
    if (!result.parse.ok) {
        // 结构畸形：result.parse.error 包含错误码、字段和精确偏移。
    }
    // result.audit.findings 包含拦截原因、严重级别和精确偏移。
}
```

需要分别执行解析和策略判断时，可使用：

```cpp
lnk_audit::ParseResult parsed = lnk_audit::Parse(bytes);
if (parsed.ok && parsed.link) {
    lnk_audit::AuditReport report = lnk_audit::Audit(*parsed.link);
    bool block = report.requires_blocking();
}
```

## 解析覆盖

- 严格校验 76 字节 `ShellLinkHeader`：`HeaderSize`、`LinkCLSID`、
  `LinkFlags`、`FileAttributes`、`ShowCommand`、保留字段。
- 完整解析 `LinkTargetIDList` 的 `IDListSize`、全部 `ItemID`、两字节终结符，
  并验证 ItemID 精确耗尽 IDList。
- 解析 `LinkInfo`、`VolumeID`、ANSI/Unicode 本地路径、`CommonNetworkRelativeLink`
  的 `NetName`/`DeviceName` 和 `CommonPathSuffix`，所有偏移均限制在
  `LinkInfoSize` 内，所有容器字符串均要求 NUL 终止。
- 按标志位固定顺序解析 `NAME_STRING`、`RELATIVE_PATH`、`WORKING_DIR`、
  `COMMAND_LINE_ARGUMENTS`、`ICON_LOCATION`。`IsUnicode` 置位时按
  UTF-16LE 字符数读取，否则按 ANSI 字节数读取，不使用隐式 NUL 终止。
- 顺序解析所有 ExtraData 块，识别 `EnvironmentVariableDataBlock`、
  `IconEnvironmentDataBlock`、`TrackerDataBlock`、`PropertyStoreDataBlock`
  和未知块，检测缺失终结符以及终结符后的未声明尾部。

`DecodedString::raw` 保留容器中的原始字节；`DecodedString::utf8` 对 Unicode
执行严格 UTF-16LE 转码，对 ANSI 因无代码页上下文而使用 Latin-1 兼容转码。

## 安全策略

`Audit()` 和 `Analyze()` 默认执行以下策略，发现项均带 `FieldKind`、
文件内绝对偏移和长度：

- `RemoteUncTarget`：路径、图标、工作目录、网络共享、设备名或环境块目标
  指向 `\\server\share`、`//server/share` 等远程 UNC。
- `RemoteUrlTarget`：目标使用 HTTP/HTTPS/WebDAV/DAV/FTP URL。
- `InterpreterInvocation`：目标或参数包含 `%COMSPEC%`、`powershell`、
  `pwsh`、`mshta`、`rundll32`、`cmd.exe`、`wscript`、`cscript`。
- `WhitespacePadding`：`COMMAND_LINE_ARGUMENTS` 中出现至少 64 个连续空白
  或换行字符，可通过阈值 `AuditOptions::whitespace_run_threshold` 调整。
- `ExtraTargetEncodingMismatch`：同一环境块的 ANSI 与 Unicode 目标不一致。
- `DoubleSidedDeception`：环境块目标与另一编码、StringData 或 LinkInfo
  声明互相矛盾。
- `TrailingPolyglot`：ExtraData 终结符之后仍存在未声明字节。
- `NonCanonicalExtraDataTerminator`：终结符 `BlockSize` 非零但小于 4。

`AuditReport::requires_blocking()` 在存在 `High` 或 `Critical` 发现时返回
`true`。`AnalysisResult::should_block()` 还会把任何结构解析失败视为需要拦截。

## 测试场景

单元测试直接构造原始二进制，覆盖：

- 合法本地 `.lnk`，包含 IDList、VolumeID、LinkInfo 和全部 Unicode StringData。
- `ICON_LOCATION` 指向 `\\evil\share\a.ico` 的 NTLM 窃取拦截。
- `COMMAND_LINE_ARGUMENTS` 中超长空格填充的偏移级检测。
- `IDListSize` 长度溢出。
- `LinkInfo` 内部偏移越界。
- `EnvironmentVariableDataBlock` 的 ANSI/Unicode 双面欺骗。
- ExtraData 终结符后的尾部 Polyglot 载荷。
- `CommonNetworkRelativeLink` 远程共享 `NetName` 提取与拦截。
