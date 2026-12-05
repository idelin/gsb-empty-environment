# BFD Guard

纯 C++17 标准库实现的 RFC 5880 BFD Keyed SHA-1 / Meticulous Keyed SHA-1 认证与会话防撕裂组件。核心库不依赖第三方密码库；SHA-1 摘要由调用方通过 `DigestCalculator` 回调注入。

## 实现范围

- 严格解析 24 字节 BFD 控制头：版本、Diagnostic、`Sta`、`P/F/C/A/D/M` 标志、`Detect Mult`、`Length`、两个 Discriminator 和三个定时器字段。
- 解析 52 字节认证控制报文：Auth Type `4/5`、Auth Len `28`、Auth Key ID、Reserved、32 位 Sequence Number 和 20 字节摘要。
- 按 RFC 5880 的槽位约定构造摘要输入：将所选 Key 以零填充到 20 字节并写入摘要槽，再把完整报文交给调用方回调计算 20 字节摘要；校验使用常量时间比较。
- 按 RFC 5880 第 6.7.4 节在 `uint32_t` 模空间实现窗口：
  - Meticulous：`1 <= (seq - RcvAuthSeq mod 2^32) <= 3 * DetectMult`。
  - Keyed：`0 <= distance <= 3 * DetectMult`，允许同序号重复，拒绝回退和越界跳跃。
  - 仅在解析、摘要、Key、Discriminator、策略和序号全部通过后提交会话状态。
- 已认证会话拒绝清除 A 位或剥离认证段的报文；拒绝 Up 状态下 `Your Discriminator == 0` 和不匹配的 Discriminator；拒绝 `P && F` 同置及超出策略的定时器。
- `KeyRegistry`/`BfdSessionGuard` 支持多个 Key ID 并存、按报文 Key ID 选钥、旧钥保留重叠期和随后移除。
- 提供静态库目标 `bfd_guard::bfd_guard`、安装规则和 CMake package 配置。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试可执行文件为 `bfd_guard_tests`，包含 164 项断言，覆盖：

- 与外部 SHA-1 计算交叉核对的 RFC 5880 52 字节已知向量。
- 密钥填入摘要槽、零填充和回调输入长度。
- `0xFFFFFFFE -> 0x00000007/0x00000008` 的 32 位回绕边界。
- Meticulous 精确重放、旧序号回放和窗口跳跃。
- 非 Meticulous 同序号允许、回退拒绝。
- 双 Key ID 平滑轮换、未知 Key ID、错误密钥和旧钥退役。
- 合法 AdminDown/Down 认证状态迁移、A 位清除/认证段剥离、旧 AdminDown 重放撕裂。
- Up 状态 Your Discriminator 归零劫持、错误 Discriminator、早期 Init 零 Your 和多点 M 位策略。
- Poll/Final 冲突、零定时器和可配置定时器范围。
- 截断、坏版本、错误 Auth Len、不支持 Auth Type 和状态位篡改导致的摘要失败。

## 集成接口

```cpp
#include <bfd_guard/bfd_guard.hpp>

bfd_guard::GuardConfig config;
config.local_discriminator = 0x11111111u;
config.digest = [](const std::uint8_t* packet, std::size_t length) {
    return my_sha1_callback(packet, length);
};

bfd_guard::BfdSessionGuard guard(config);
guard.addKey(7, key_material);

const bfd_guard::GuardResult result = guard.handle(datagram.data(), datagram.size());
if (!result.accepted) {
    // result.reason 与 result.detail 可直接用于丢弃计数和诊断日志。
}
```

回调收到的缓冲区是完整 52 字节 BFD 报文，其中最后 20 字节摘要槽已由库替换为所选密钥的 20 字节零填充形式；回调应返回该报文的 SHA-1。不要把该回调实现成 HMAC：RFC 5880 Keyed SHA-1 的规范是“密钥位于摘要槽后对整包计算 SHA-1”。

使用 CMake 子目录：

```cmake
add_subdirectory(path/to/bfd-guard)
target_link_libraries(router_control_plane PRIVATE bfd_guard::bfd_guard)
```

安装后可使用：

```cmake
find_package(bfd_guard 1.0 REQUIRED)
target_link_libraries(router_control_plane PRIVATE bfd_guard::bfd_guard)
```

核心组件不内置线程同步；多线程调用方应在会话外层串行化 `handle` 和 Key 管理操作。
