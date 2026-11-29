# webp_guard

面向媒体上传安全网关与浏览器前置图像过滤模块的 **WebP 静态安全审计库**。
在不实际解码像素的前提下，对不可信 WebP 的 RIFF 容器与帧头做边界、标志与
维度核验，阻断 Polyglot 尾部走私、Chunk 尺寸回绕越界读、奇偶填充隐蔽通道、
伪造 `VP8X` 标志夹带元数据以及超大画布像素炸弹等攻击。

- 语言标准：C++17，仅依赖 C++ 标准库，零第三方依赖。
- 交付形态：静态库 `libwebp_guard.a` 与公共头文件，可直接嵌入宿主进程。
- 编译要求：`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警。

## 目录结构

- `include/webp_guard/webp_guard.hpp`：公共 API、策略与错误码定义。
- `src/webp_guard.cpp`：审计实现。
- `tests/webp_guard_test.cpp`：攻防场景单元测试（无外部测试框架）。
- `CMakeLists.txt`：静态库与测试目标构建配置。

## 公共接口

```cpp
#include "webp_guard/webp_guard.hpp"

webp_guard::Policy policy;          // 使用默认阈值，或按需覆盖
policy.max_dim   = 16383;           // 单边长上限
policy.max_pixels = 16383ULL * 16383ULL;  // 总像素上限（像素炸弹阈值）
policy.reject_unknown_chunks = true;      // 严格拦截未知私有 FourCC

webp_guard::Result r = webp_guard::audit(file_bytes, file_size, policy);
if (!r.ok) {
    // r.code 为机器可读错误码，r.offset 为首个违规字节偏移，r.message 为说明
}
// r.width / r.height 为核验后的画布维度，r.animated / r.alpha / r.frame_count
// 为审计得到的容器级属性。
```

`audit` 同时提供 `std::vector<uint8_t>` 重载；`error_code_name` 返回错误码的
稳定字符串名，便于日志与告警聚合。

## 审计要点

1. **容器边界与防回绕**：校验 12 字节 `RIFF`/`riff_size`/`WEBP` 头，强制
   `riff_size >= 4` 且 `8 + riff_size == file_size`，从根上阻断 `riff_size`
   小于实际长度的尾部 Polyglot 载荷；逐 Chunk 以 64 位运算核验
   `8 + chunk_size` 不回绕、不越界，并精准消费至文件末尾。
2. **奇偶填充防藏毒**：任何奇数尺寸 Chunk 的 1 字节对齐填充必须存在且严格
   为 `0x00`，包括顶层 Chunk 与 `ANMF` 内嵌子块。
3. **VP8X 标志双向一致**：核验保留位/保留字节全零、画布边长与总像素阈值；
   `ICCP/ALPH/EXIF/XMP/ANIM` 标志与实际 Chunk 精确双向匹配，单值块禁止重复，
   并强制标准 Chunk 顺序。
4. **ANIM/ANMF 嵌套边界**：`ANIM` 固定 6 字节；每个 `ANMF` 校验 16 字节帧头、
   帧矩形不得越出画布，子块仅允许可选 `ALPH` 后接单条 `VP8 `/`VP8L`，且
   递归执行尺寸与零填充核验。
5. **帧头维度交叉核验**：`VP8 ` 关键帧头（关键帧、`show_frame=1`、同步码
   `9D 01 2A`、14 位宽高）与 `VP8L` 5 字节头（签名 `0x2F`、版本号为 0、
   28 位宽高）解码出的维度必须与 `VP8X` 画布或所属 `ANMF` 帧矩形精确一致。
6. **ALPH 与私有块拦截**：校验 `ALPH` 控制字段保留位与压缩方式（仅 0/1），
   未压缩载荷长度须等于 `W * H`；默认拒绝任何未知 FourCC 私有块。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

测试覆盖合法 `VP8 `/`VP8L` 与带 `ALPH`/`ANIM`/`ANMF` 的 `VP8X` 全量通过，
以及 `riff_size < file_size` 尾部拼接、`chunk_size` 回绕/越界、奇数填充非零、
标志位夹带 `EXIF`、`ANMF` 帧越界、`VP8L` 维度失配、像素炸弹等攻防场景。
