# fits_guard — 不可信 FITS 摄取安全校验与阻断库

面向科学数据接入网关 / 图像预处理前端解析服务的 C++17 纯标准库。它在
FITS 解析器接触不可信文件之前，按 HDU（Header and Data Unit）逐段校验
80 字节头卡、结构关键字、维度体积算术以及 BINTABLE 变长数组堆描述符，
把整数回绕、超大声明、关键字走私与堆区越界等攻击面在库内阻断并返回
稳定的错误码。

## 安全模型

- 输入为调用方持有的字节缓冲区（或文件），库只读取、不按声明维度分配
  任何数据内存；所有跨字段/跨块访问都有边界检查。
- 体积公式
  `data_bytes = (|BITPIX| / 8) * GCOUNT * (PCOUNT + prod(NAXIS_i))`
  全程使用 `uint64_t`  checked 乘加，溢出即拒绝。
- 声明体积必须落在输入剩余字节与 2880 对齐块之内，并受每 HDU 配额约束。
- BINTABLE 的 `P`（两个 32 位**有符号**整数）/ `Q`（两个 64 位**有符号**
  整数）描述符按大端读取；`count`/`heap_offset` 为负、`count*元素宽`
  溢出、`offset+长度` 超出 `PCOUNT`、或 `THEAP + offset + 长度` 越过
  HDU 数据末尾（跨 HDU）均被阻断。
- 头卡逐字节扫描控制字符/非 ASCII；`END` 之后的填充区必须全为空格；
  Primary 强制 `SIMPLE=T` 且为首张卡，结构关键字按规范顺序单调出现且
  唯一；`BITPIX` 仅允许 `8,16,32,64,-32,-64`。

## 目录结构

```
include/fits_guard/fits_guard.hpp  公共 API（Report / Options / HduInfo）
src/fits_guard.cpp                  解析与校验实现（纯 C++17）
tests/fits_builder.hpp              测试用 FITS 字节构造器/攻击夹具
tests/test_fits_guard.cpp           29 个测试用例、1100+ 项断言
tools/fits_check.cpp                命令行校验工具（退出码 0 通过 / 1 阻断 / 2 用法或 IO）
tools/gen_fixtures.cpp              生成合法与攻击夹具（供 CTest/CLI 冒烟）
examples/basic_usage.cpp            前端服务嵌入示例
CMakeLists.txt                      库 + 测试 + 工具 + CTest
```

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

只跑单元测试：

```bash
./build/fits_guard_tests
```

命令行校验：

```bash
./build/fits_check path/to/file.fits
./build/fits_check file.fits --max-declared-bytes 67108864 --max-axes 999
```

 sanitizer 验证（ASan + UBSan）：

```bash
cmake -S . -B build-san -DFITS_GUARD_SANITIZE=ON
cmake --build build-san -j && ctest --test-dir build-san
```

CMake 选项：`FITS_GUARD_BUILD_TESTS`（默认 ON）、`FITS_GUARD_BUILD_TOOLS`
（默认 ON）、`FITS_GUARD_SANITIZE`（默认 OFF）。macOS 上若 `/usr/bin/ar`
是需要 xcode-select 的垫片，CMake 会自动回退到
`/Library/Developer/CommandLineTools/usr/bin/ar`。

## 嵌入用法

```cpp
#include "fits_guard/fits_guard.hpp"

fitsguard::Options options;                 // 可用默认安全阈值，按需收紧
options.max_declared_data_bytes = 256ULL * 1024 * 1024;

fitsguard::Report report = fitsguard::validateFile("/incoming/frame.fits", options);
// 或对已读入内存的缓冲：fitsguard::validate(data.data(), data.size(), options);

if (!report.valid) {
    for (const auto& e : report.errors) {
        std::cerr << "HDU " << e.hdu_index << " "
                  << fitsguard::error_code_name(e.code)
                  << " (" << e.keyword << "): " << e.message << "\n";
    }
    // 隔离/丢弃文件并记录审计事件；不要把该缓冲交给下游 FITS 解析器。
    return;
}

for (const auto& hdu : report.hdus) {
    // hdu.kind: "PRIMARY" | "IMAGE" | "TABLE" | "BINTABLE"
    // hdu.naxis / hdu.data_bytes / hdu.columns / hdu.heap_cells_scanned ...
}
// 校验通过后再调用既有 FITS 解析服务。
```

库不抛异常处理畸形输入：所有拒绝都体现在 `Report::errors` 中；
`validateFile` 的打开/读取失败返回 `ErrorCode::IoError`。

## 覆盖的攻击场景（单元测试）

- 合法样本：Primary + IMAGE + ASCII TABLE + 含 `P`/`Q` 变长列的 BINTABLE
  多 HDU；显式 `THEAP=NAXIS1*NAXIS2`；带间隙的 Appendix B.1 风格 `THEAP`。
- 维度/体积：`2^32 × 2^32` 乘积回绕、`BITPIX=64` 体积链溢出、超大
  `NAXIS`、负维度、配额超限、声明体积超出剩余字节、2880 对齐块截断。
- 关键字走私：缺失 `END`、控制字符、重复 `BITPIX`/`NAXISi`/`TFORMn`、
  Primary 顺序颠倒与 `SIMPLE` 不在首卡、`SIMPLE=F`、非法 `BITPIX`、
  `END` 后藏卡、`=` 分隔符畸形、未知 `XTENSION`。
- 堆区越界：偏移超出 `PCOUNT`、P 负偏移（`0xFFFFFFFF`）、Q 负计数
  （`0xFFFFFFFFFFFFFFFF`）、计数×元素宽溢出、`offset+长度` 回绕、
  `THEAP=2880` 跨 HDU、超大 Q 偏移。
- 健壮性：800 组随机/变异输入在 ASan+UBSan 下无崩溃、无诊断。

## 错误码

完整枚举见 `include/fits_guard/fits_guard.hpp` 的 `ErrorCode`；稳定字符串
由 `fitsguard::error_code_name()` 提供（如 `DIMENSION_PRODUCT_OVERFLOW`、
`DUPLICATE_KEYWORD`、`TRUNCATED_DATA_BLOCK`、`HEAP_ARRAY_OUT_OF_BOUNDS`、
`HEAP_NEGATIVE_DESCRIPTOR` 等），可直接用于审计日志与流水线阻断决策。
