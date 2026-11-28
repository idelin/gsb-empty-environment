# arsc_guard

`arsc_guard` 是一个零第三方依赖的 C++17 静态库，用于在安全网关中严格解析
Android `resources.arsc`。解析器只接受完整、连续且无尾随载荷的
`ResChunk_header` 树，并在任何越界、编码歧义或资源覆盖发生前返回错误。

## 构建与测试

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标为 `arsc_guard`（别名 `arsc_guard::arsc_guard`），公开头文件为
`include/arsc_guard/arsc_guard.h`。CMake 对库和测试统一启用
`-std=c++17 -Wall -Wextra -Wconversion -Werror`。

嵌入调用示例：

```cpp
#include "arsc_guard/arsc_guard.h"

const arsc_guard::ParseResult result =
    arsc_guard::Parse(bytes.data(), bytes.size());
if (!result.ok) {
  // result.error.code / offset / message 可用于拒绝与取证。
  return false;
}
// result.table.global_strings / packages 为解析摘要。
```

`ParseFile()` 仅为便利接口，解析核心不接触文件系统。所有输入指针只在调用期间
借用，解析完成后返回的字符串、配置和资源值均已被复制。

## 严格校验范围

- 顶层必须是 `RES_TABLE_TYPE (0x0002)`，`headerSize == 12`、`size == file_size`，
  `packageCount >= 1`，并拒绝尾部隐藏载荷。
- 所有子块统一校验 `headerSize >= 8`、`headerSize <= size`、父子区间关系，
  子块序列必须从父块 `headerSize` 开始并紧邻覆盖到父块末尾。
- 字符串池校验 UTF-8/UTF-16 长度前缀、精确 NUL、UTF-8 序列合法性、
  UTF-16 代理对合法性、字符长度与实际 UTF-16 单元数一致性。
- 样式 Span 链必须由 `0xFFFFFFFF` 终结，字符串索引合法，`firstChar <= lastChar`，
  且不同链不得共享/重叠 Span 记录，避免二次复杂度滥用。
- Package 的 128 UTF-16 名称、`typeStrings`/`keyStrings` 偏移及两个内嵌池均被
  交叉校验。
- `TYPE_SPEC` 与 `TYPE` 的 id、条目表、`entriesStart`、条目/映射边界、key 引用、
  字符串值引用均逐项校验，资源条目区间不得重叠。
- 同一 `(package_id, type_id, config)` 的 `TYPE` 块会被拒绝；配置键忽略
  `ResTable_config.size` 字段并裁剪尾随零字节，以拦截等价配置的阴影覆盖。

## 错误模型

`ParseResult::error` 包含稳定的 `ErrorCode`、绝对文件偏移和可读消息。典型错误
包括 `kChunkOutOfBounds`、`kHiddenTrailingData`、`kStringOffsetOutOfBounds`、
`kMissingStringTerminator`、`kInvalidStringLengthPrefix`、
`kInvalidStyleSpanReference`、`kInvalidKeyIndex` 与
`kDuplicateTypeConfig`。

## 测试覆盖

测试构造器生成真实的树形 `resources.arsc`，并分别以 UTF-8 与 UTF-16 字符串池
解析合法样本。攻防用例覆盖：

- 字符串偏移越界、偏移表覆盖 `stringsStart`；
- UTF-8/UTF-16 缺失 NUL、UTF-8 字节长度溢出、字符长度伪造；
- 非法 UTF-8 序列、非法 UTF-16 代理对；
- Span 字符串索引越界、`firstChar > lastChar`、链未终结；
- 非法 `key.index`、重复配置块、子块越界、尾部隐藏载荷与空输入。
