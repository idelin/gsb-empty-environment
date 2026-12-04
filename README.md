# Bitcode Guard

C++17 纯标准库实现的 LLVM Bitcode 静态安全解析库，面向编译网关的外部提交门禁。库不链接 LLVM，不执行 Bitcode，只按 LLVM Bitstream 语法逐位遍历并做有界校验。

## 能力范围

- 识别 20 字节 Little-Endian BC 包装头 `0x0B17C0DE`，校验版本、偏移、长度和范围；同时识别裸 LLVM Bitstream 魔数 `42 43 C0 DE`。
- 逐位解码 `Fixed`、`VBR`、`Char6`、`Blob`、Array，并按 LLVM 的 LSB-first 位打包和 32 位对齐规则处理跨字节字段。
- VBR 严格限制 chunk 宽度和 64 位结果范围，移位前检查实际最高有效位，拒绝超长续传、移位回绕和无限续片。
- 校验 `ENTER_SUBBLOCK` 的新缩写码宽度必须在策略区间（默认 `[2, 32]`），拒绝 0、1 和大于 32 的宽度。
- 校验块尺寸字段的 32 位对齐、声明字数、块结束边界、`END_BLOCK` 和对齐填充；块长度按当前 LLVM 编码语义表示“尺寸字之后的 32 位字数”。
- 限制嵌套深度、缩写数量、操作数数量、 unabbrev 操作数数量、Array 长度和 Blob 长度，避免计数驱动的大分配或长循环。
- 维护当前块的局部 `DEFINE_ABBREV` 表，以及 `BLOCKINFO` 中 `SETBID` 关联的跨块缩写表；目标块有效 ID 顺序为 BLOCKINFO 继承项在前、块内局部定义在后。
- 拦截未定义缩写引用、缩写索引越界、非法操作数编码、非法 Fixed/VBR 宽度、Array/Blob 结构错误、BLOCKINFO 缺少 `SETBID`、截断流和越界读取。
- 返回结构化 `ParseResult`：是否通过、错误码、消息、位/字节位置、深度、统计信息和 BLOCKINFO 表摘要。

## 目录

- `include/bitcode_guard/bitcode_guard.hpp`：公共 API、配置、结果和 `BitCursor`。
- `src/bitcode_guard.cpp`：容器识别、安全位游标和 Bitstream 遍历器。
- `tests/test_bitcode_guard.cpp`：无外部测试框架的单元测试与比特流构造器。
- `tests/fixtures/apple_clang_hello.bc`：本机 Clang 生成的 BC 包装真实样本。
- `examples/check_bitcode.cpp`：网关可参考的文件检查 CLI。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/bitcode_guard_check tests/fixtures/apple_clang_hello.bc
```

也可以直接编译测试：

```sh
clang++ -std=c++17 -Wall -Wextra -Wpedantic \
  -Iinclude \
  -DBITCODE_FIXTURE_DIR=\"$PWD/tests/fixtures\" \
  tests/test_bitcode_guard.cpp src/bitcode_guard.cpp \
  -o bitcode_guard_tests
./bitcode_guard_tests
```

测试包含 800 余个断言，覆盖合规局部缩写流、包装流、Char6/Array/Blob、BLOCKINFO 继承、真实 Clang 样本，以及超深嵌套、宽度 0/1/33、巨型块长、非零填充、非法缩写、未定义缩写、VBR 溢出、截断前缀和确定性变异流。

## 网关调用示例

```cpp
#include "bitcode_guard/bitcode_guard.hpp"

#include <cstdint>
#include <vector>

bitcode_guard::ParseResult inspect_submission(
    const std::vector<std::uint8_t>& submission) {
    bitcode_guard::Config config;
    config.maxInputBytes = 64U * 1024U * 1024U;
    config.maxBlockDepth = 24;
    config.maxAbbrevOperands = 256;

    return bitcode_guard::validateBitcode(submission, config);
}
```

网关应在调用真正 LLVM/编译流程前检查 `result.ok`；拒绝时记录 `result.error`、`result.errorMessage`、`result.diagnostic.bitOffset` 和 `result.diagnostic.depth`。库本身只做格式安全门禁，不推断 LLVM IR 语义合法性。

## 安全设计说明

解析器不使用异常跨越公共 API；内部解析失败转换为 `ParseResult`。所有位读取都检查当前输入和块边界，所有长度计数都先与策略上限及剩余位比较。递归遍历深度受 `maxBlockDepth` 限制，默认值远低于正常 LLVM Bitcode 的嵌套层级。
