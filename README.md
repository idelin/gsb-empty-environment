# ICC Profile Validator

一个可嵌入的 C++17 静态库，用于在把 ICC Profile 交给色彩管理或图像解码器之前，
对 ISO 15076-1（ICC v2/v4）字节流做结构与边界审计。实现零第三方依赖，只依赖
C++17 标准库。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标为 `icc_validator`，CMake 别名是 `icc::validator`。库和测试目标均以
`-std=c++17 -Wall -Wextra -Wconversion -Werror`（MSVC 为 `/W4 /WX`）编译。

## 使用

```cpp
#include "icc_validator.hpp"

#include <vector>

std::vector<std::uint8_t> bytes = load_profile();

icc::ValidationOptions options;
options.max_clut_elements = 1U << 20;   // 每个 CLUT 最多约 100 万项
options.max_clut_bytes = 8U << 20;      // 每个 CLUT 最多 8 MiB

const icc::ValidationResult result =
    icc::validate_profile(bytes, options);
if (!result.ok()) {
    // result.error.code / tag_index / tag_signature / offset / message
    log_rejection(result.error);
}
```

`icc::ProfileValidator` 提供同样的能力：

```cpp
icc::ProfileValidator validator(options);
const icc::ValidationResult result = validator.validate(bytes);
```

`max_clut_elements` 与 `max_clut_bytes` 的值为 `0` 时拒绝所有非空 CLUT；
设置为 `UINT64_MAX` 可关闭对应限制。默认限制分别为 16,777,216 个元素和
64 MiB。限制针对解码后的 CLUT，在计算尺寸之后、任何分配之前执行。

## 校验范围

- 128 字节大端 Header：`ProfileSize` 精确匹配输入长度、`acsp` 魔数、ICC
  Major 版本 2/4、Device Class、Data Color Space、PCS 为 `XYZ ` 或 `Lab `。
- Tag Table：TagCount 与表边界、重复签名、回指 Header/Tag Table、4 字节
  对齐、32 位范围溢出、ProfileSize 越界。
- Tag 区间：任意两条 Tag 仅允许完全相同的 `(offset, size)` 共享；包含、
  相交或部分区间重叠一律拒绝。
- `mft1` / `mft2`：输入/输出通道 1..15、网格点数 2..255，使用 64 位受检
  乘法和加法计算 `o * g^i`、CLUT 字节数及输入表/CLUT/输出表总长度。
- `mAB ` / `mBA `：输入/输出通道、逐维网格点、精度、CLUT 指数乘积、
  B-Curve/Matrix/M-Curve/CLUT/A-Curve 五个内部偏移的对齐、边界、长度和
  相互重叠。
- `curv` / `para`：曲线计数与 2 字节表、参数函数类型 0..4 对应的
  1/3/4/5/7 个 s15Fixed16 参数及截断检查。
- `mluc`：记录表尺寸、每条记录 `(length, offset)` 范围以及偶数
  UTF-16BE 字节长度。
- 未识别的 Tag 类型保持不透明，但仍受 Tag Table、区间和最小 8 字节类型
  头的通用约束。

## 测试覆盖

`tests/test_icc_validator.cpp` 覆盖合法 v2/v4 Profile、合法 `mft1`/`mft2`/
`mAB `、重复 Tag、包含与部分区间重叠、完全共享 Tag、Tag 回指/越界/未对齐/
32 位溢出、`lut16` 的 `g^i` 元素与字节溢出、可配置 CLUT 上限、`mAB ` 子偏移
重叠与越界、CLUT 网格乘积炸弹、非法/截断 `para`、截断 `curv` 以及非法
`mluc` 文本范围。
