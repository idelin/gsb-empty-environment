# AXML Manifest Audit

零第三方依赖的 C++17 静态库，用于在 APK 解包或应用市场审核流水线中，
对二进制 `AndroidManifest.xml`（Android Binary XML / AXML）执行结构边界和
Manifest 语义安全审计。库本身不依赖 Android SDK，也不会把输入字节强转为
未对齐的 C 结构体。

## 审计范围

- 顶层必须是 `RES_XML_TYPE (0x0003)`，`headerSize == 8`，
  `size == input.size()`，拒绝尾随 Overlay 字节。
- 所有子 Chunk 必须 4 字节对齐，满足 `headerSize >= 8`、
  `size >= headerSize`，并通过安全加/乘法检查精确消费父 Chunk。
- `RES_STRING_POOL_TYPE` 的字符串/样式偏移表、UTF-8（1/2 字节双长度前缀）
  和 UTF-16LE（1/2 单元长度前缀）字符串、NUL 终止符及 Style Span 列表全部
  做边界检查。
- `RES_XML_RESOURCE_MAP_TYPE` 条目数不得超过字符串数，资源 ID 与字符串名
  的框架属性绑定必须一致。
- XML 命名空间和元素使用显式栈校验；拒绝栈下溢、名称/命名空间失配、
  未闭合标签以及根节点闭合后的多根隐藏节点。
- `START_ELEMENT` 的 `headerSize` 必须为 16，`attributeSize` 必须为 20；
  属性表、`idIndex`/`classIndex`/`styleIndex` 和全部字符串索引均严格校验。
- 同一元素上的重复属性名、重复资源 ID、`rawValue`/`Res_value` 冲突、
  `android:debuggable`、`android:exported`、`android:allowBackup` 的
  布尔视图分歧均报告为错误。
- `<uses-permission>` 只允许作为 `<manifest>` 的直接子节点；在 XML 节点
  扩展头、属性表间隙或块尾非零填充区夹带的数据会被拒绝。

## 公开接口

```cpp
#include "axml_audit.hpp"

std::vector<std::uint8_t> manifest = read_axml_bytes();
axml_audit::AuditResult result =
    axml_audit::audit_android_manifest(manifest);

if (!result.ok()) {
    for (const axml_audit::Issue& issue : result.issues) {
        // issue.code, issue.offset, issue.message
    }
}

for (const std::string& permission : result.permissions) {
    // 已通过结构与位置审计的 uses-permission 名称
}
```

`IssueCode` 覆盖顶层/Chunk 边界、字符串池、资源映射、XML 栈、属性遮蔽、
值冲突、资源 ID 绑定欺骗和隐藏权限等类别；`to_string(IssueCode)` 可用于
日志和策略映射。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标为 `axml_audit`。源码和测试以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译，测试样本由测试代码
直接构造，不依赖外部 APK/AXML 文件。

单元测试包含合法 UTF-8、UTF-16LE、Style Span 清单，以及 Overlay、
Chunk 长度回绕/截断、字符串偏移越界、缺失 NUL、属性表越界、未闭合标签、
根闭合后隐藏节点、重复 `android:exported`、布尔 raw/typed 冲突、
`android:debuggable` 资源 ID 绑定欺骗、隐藏 `<uses-permission>` 和
命名空间失配等攻击场景。
