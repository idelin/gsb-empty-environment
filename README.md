# DELTA_BINARY_PACKED (Parquet) 编解码库

零外部依赖的 C++17 实现，严格遵循 Apache Parquet `DELTA_BINARY_PACKED`
编码规范，可直接嵌入列式存储编码层，支持 `int32_t` 与 `int64_t`。

## 特性

- Header：`block_size`、`miniblocks_per_block`、`total_value_count` 与
  ZigZag 编码的 `first_value` 全部按 ULEB128 写入。
- Block：差分使用无符号回绕减法 `delta = cur - prev`（模 2^N，无有符号
  溢出 UB），块内有符号最小差分 `min_delta` 经 ZigZag 写入，其余差分转为
  非负无符号偏移。
- Miniblock：独立计算最小位宽 `bit_width in [0, 64]`，全相等时位宽为 0、
  负载占 0 字节；先写整块位宽字节数组，再按 LSB-first 紧凑位打包。
- 尾块：仅序列化覆盖剩余有效差分所需的 miniblock，最后一个 miniblock
  不足部分以 0 补齐打包，解码端按 `total_value_count` 截断补零。
- 严格校验：截断流、超过 64 的位宽、非法/越界 `block_size`、超长
  ULEB128、尾随垃圾字节与空指针均返回明确错误码。

## 文件

- `include/delta_binary_packed.hpp`：公共 API 与错误码。
- `src/delta_binary_packed.cpp`：编解码实现（显式实例化 int32/int64）。
- `tests/test_delta_binary_packed.cpp`：标准字节向量、极值、零位宽、
  非对齐长度、随机往返与畸形流测试。

## 用法

```cpp
#include "delta_binary_packed.hpp"

std::vector<std::int64_t> values = {10, 11, 12, 15};
std::vector<std::uint8_t> bytes;
auto enc_err = delta_packed::Encode(values, bytes);

std::vector<std::int64_t> decoded;
auto dec_err = delta_packed::Decode(bytes, decoded);
```

## 构建与测试

零告警编译：

```
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
    src/delta_binary_packed.cpp tests/test_delta_binary_packed.cpp -o tests
./tests
```

或使用 CMake / CTest：

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```
