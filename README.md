# SHIM6 Security State Machine Library

无第三方依赖的 C++17 静态库，实现 RFC 5533（SHIM6）与 RFC 5534（REAP）所需的安全编解码、
四步上下文建立、Responder Validator 无状态签发/核验、Locator List 归属校验和可达性探测裁决。

## 能力范围

- 纯 C++17、仅使用标准库；CMake 构建为静态库 `shim6_security`。
- 内置 SHA-256 与 HMAC-SHA-256，并通过 RFC 4231 / SHA-256 已知向量测试。
- 严格编解码 SHIM6 控制头：
  - 1..4 为 `I1/R1/I2/R2`，64..68 为 Update/UpdateAck/Keepalive/Probe/Error。
  - 47-bit Context Tag、16-bit one's-complement 校验和、8 字节头部长度单位。
  - TLV 选项、规范长度、零填充、重复核心选项和越界长度检查。
  - 支持 `Responder Validator(1)`、`Locator List(2)`、`ULID Pair(6)` 及 8 字节 Payload 头。
- `ValidatorAuthority` 使用本地可轮换 HMAC 密钥、密钥 ID、秒级时间窗和规范会话绑定：
  - 绑定双方 ULID、Initiator/Responder Context Tag、双向 Nonce 与签发时间。
  - R1 完全无状态，不分配上下文；伪造 I1 洪泛不会消耗上下文表。
  - I2 才验证 Validator、Locator List 和重放记录并创建有界上下文。
  - 支持密钥轮换重叠期、过期/未来时间拒绝、HMAC 恒定时间比较和 Validator MAC 重放缓存。
- `HandshakeInitiator` / `HandshakeResponder` 驱动 I1→R1→I2→R2，并强制：
  - ULID Pair、Context Tag、Initiator Nonce、Responder Nonce 一致性。
  - 调用方注入 `LocatorOwnershipCallback` 校验每个 Locator List。
  - 拒绝未授权定位符、非规范选项长度、重复 Validator/ULID/Locator 选项。
  - 拒绝 Locator List Generation Number 回退和上下文标签碰撞。
- `ReapEngine` 实现 Keepalive 与 Probe：
  - 核对接收 Context Tag、ESTABLISHED 状态、外层地址与 Probe 当前条目。
  - 维护发送 Probe Nonce、接收 Probe 记录和报告匹配。
  - 只有本端 Nonce 被对端回报告且反向路径也被观察到时才确认路径切换。
  - 阻断未知 Nonce 报告、Nonce 同值异路径、未授权路径和违规状态跃迁。
- `LocatorUpdateEngine` 覆盖 RFC 5533 Update Request/ACK 的 Generation 单调推进与重放 Nonce 核对。

## 目录

- `include/shim6/`：公共 API。
- `src/`：密码学、地址、编解码、Validator、握手、REAP、Update 和上下文表实现。
- `tests/`：零第三方依赖测试框架与 24 个自包含测试。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure

# 或直接运行测试二进制
./build/shim6_tests
```

当前验证环境为 Apple clang 21 + CMake 4.2；在 Command Line Tools 路径存在时，
CMake 会自动选择 `/Library/Developer/CommandLineTools/usr/bin/ar` 和 `ranlib`。

## 集成要点

调用方负责提供：

- `RandomSource`：Context Tag、Nonce 和 Probe Nonce；测试使用确定性 `FixedRandom`。
- `Clock`：Validator 时间窗；测试使用可前进的 `FixedClock`。
- `LocatorOwnershipCallback`：按 ULID/HBA/CGA/前缀或本机策略核验 Locator。
- `PacketEnvelope { source, destination, shim }`：外层 IPv6 地址与完整 SHIM6 控制字节。

测试中的最小编排位于 `tests/test_helpers.hpp`，完整攻击矩阵位于
`tests/test_attacks.cpp`，REAP 双向闭环位于 `tests/test_reap.cpp`。

## 测试覆盖

- SHA-256/HMAC 标准向量与流式哈希一致性。
- IPv6 解析/格式化、47-bit Tag、校验和篡改、截断和选项长度异常。
- 四步握手字段、选项复制、ULID/Tag/Nonce 双向绑定和上下文表计数。
- Validator 活跃密钥、轮换重叠、过期、MAC 篡改和时间窗。
- Keepalive 标签/定位符校验与 Probe 双向路径切换闭环。
- 300 次 I1 洪泛不创建响应端上下文。
- 过期 Validator、同一 Validator 二次 I2 重放、跨会话 Validator 替换。
- I1/I2/R1 未授权定位符注入、Generation 回退、上下文表容量耗尽和 Tag 碰撞。
- Update Request/ACK 闭环、Generation 回退、错误 Tag 和未知 ACK Nonce。

所有测试均不依赖网络、socket 或第三方库。
