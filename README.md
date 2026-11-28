# dexaudit

`dexaudit` 是一个可嵌入 Android 静态检测引擎的 C++17 DEX 结构审计库。
它不依赖任何第三方库，内置 Adler-32、SHA-1、严格 ULEB128/SLEB128 和
MUTF-8 校验，用于在加载或反编译字节码之前拒绝被篡改、截断或布局重叠的
DEX 035 至 041 文件。

## 审计范围

- 校验 `dex\n035\0` 至 `dex\n041\0` 魔数、112 字节头、小端标记
  `0x12345678`、`file_size` 与输入长度严格一致，以及 link/data 区间。
- 对 `[12, file_size)` 重算 Adler-32，对 `[32, file_size)` 重算 SHA-1，
  分别与 `checksum`、`signature` 比对。
- 校验六张核心索引表的 4 字节对齐、定长乘法溢出、文件边界和不重叠布局。
- 解析 `map_list`，拒绝重复类型，并将六个核心索引表的 `(size, offset)`
  与 Header 声明逐项交叉校验。
- 对 `string_data`、`type_list`、`class_data`、`code_item` 和 `map_list`
  的实际数据区间执行 data-section 边界及重叠检查。
- 严格限制 LEB128 为 5 字节，拒绝第 5 字节溢出、继续位非零和文件尾截断。
- 按 `string_ids` 遍历 MUTF-8 字符串，校验 UTF-16 单元数、非法编码和
  NUL 终止符。
- 遍历 `class_defs`/`class_data_item`，校验字段与方法增量索引单调且不越界。
- 校验 `code_item` 的寄存器约束、指令流边界、try 覆盖范围和 handler 目标，
  并解析 catch handler 链以验证 `handler_off` 边界。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标为 `dexaudit`，CMake 别名 `dexaudit::dexaudit`。默认对库和测试启用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

可通过 `-DDEX_AUDIT_BUILD_TESTS=OFF` 只构建静态库。

## 嵌入接口

```cpp
#include "dexaudit/dex_audit.h"

#include <fstream>
#include <vector>

std::ifstream input("classes.dex", std::ios::binary);
std::vector<std::uint8_t> bytes;
char chunk = '\0';
while (input.get(chunk)) {
  bytes.push_back(static_cast<std::uint8_t>(chunk));
}

dexaudit::AuditResult result = dexaudit::audit_dex(bytes);
for (const auto& diagnostic : result.diagnostics) {
  // diagnostic.code、diagnostic.offset、diagnostic.message
  // 可接入现有日志或策略引擎。
}
```

`AuditResult::ok()` 表示没有诊断。库不抛出 DEX 结构异常；诊断最多保留
512 条，`diagnostics_truncated` 表示后续诊断已被截断。

底层函数也可独立复用：

- `adler32`, `sha1`
- `decode_uleb128`, `decode_sleb128`
- `error_code_name`, `leb128_status_name`

## 安全策略

审计器采用保守策略：`data_off + data_size` 必须正好结束于 `file_size`；
核心索引表必须位于 data section 之前；map_list 必须存在并描述自身和 Header；
数据区中的已识别条目必须唯一、在界内且不与其它已识别区间重叠。合法 DEX
中允许共享的 `type_list` 引用会去重，而重复引用 `class_data_item` 或
`code_item` 会被视为可疑共享区间。

测试夹具在 `tests/dex_fixture.h` 中现场构造合法 035/039/041 DEX，并在
`tests/test_dex_audit.cpp` 中覆盖校验和/签名失配、尾部附加载荷、map 欺骗、
索引重叠、6 字节 ULEB128、MUTF-8、寄存器越界、指令流越界及 try/handler
越界攻击。
