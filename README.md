# G.9959 / Z-Wave S2 纯 C++17 安全帧组件

本项目是一个无外部依赖的嵌入式 S2 安全帧参考组件，使用 C++17 标准库实现 AES-128-ECB、AES-128-CCM（8 字节标签）、AES-128 CTR_DRBG、S2 扩展头/AAD 绑定、单播 SPAN 状态机、多播 MPAN/MOS 失步重协商、三级安全等级单调防降级和 8 位序号回绕防重放。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接运行三个测试程序：

```sh
./build/s2_crypto_tests
./build/s2_protocol_tests
./build/s2_wrap_resync_tests
```

测试不依赖 GoogleTest 或其他第三方框架；`tests/test_helpers.hpp` 提供轻量断言和确定性密钥/nonce 测试夹具。

## 目录结构

- `include/s2/aes128.hpp`、`src/aes128.cpp`：FIPS-197 AES-128 加解密与 ECB 分块接口。
- `include/s2/ccm.hpp`、`src/ccm.cpp`：固定 13 字节 CCM nonce、8 字节标签、AAD/长度编码和常量时间标签校验。
- `include/s2/ctr_drbg.hpp`、`src/ctr_drbg.cpp`：AES-128 CTR_DRBG 实例化、生成、重播种和状态快照/恢复。
- `include/s2/security_level.hpp`、`src/security_level.cpp`：`Unauthenticated < Authenticated < AccessControl` 等级、Z-Wave 风格 key mask `0x01/0x02/0x04` 和 8 位滑动序号窗。
- `include/s2/s2_extension.hpp`、`src/s2_extension.cpp`：SPAN、MPAN、MGRP、MOS TLV、key bits、critical 位和未知扩展解析。
- `include/s2/s2_frame.hpp`、`src/s2_frame.cpp`：帧编解码与 S2 AAD 规范化编码。
- `include/s2/s2_session.hpp`、`src/s2_session.cpp`：`S2Endpoint` 会话路由、SPAN/MPAN 状态机、等级策略、CCM 事务和原子回滚。
- `tests/test_crypto.cpp`：AES 已知答案、RFC 3610 CCM Vector #1、DRBG 独立向量和回滚测试。
- `tests/test_protocol.cpp`：AAD 字段绑定、SPAN 状态迁移、防降级、跨 HomeID、未知关键扩展和 CCM 失败原子回滚。
- `tests/test_wrap_resync.cpp`：255→0 回绕、重复/旧序号拒绝、MOS+MPAN 重协商、损坏 MOS 帧回滚重试和 SPAN 扩展重同步。

## 帧与 AAD

组件定义的固定外层帧为：

```text
magic "S2" | version | kind | HomeID u32 BE | source NodeID u8 |
destination NodeID u8 | Sequence Number u8 | extension length u8 |
message length u16 BE | S2 extension block | CCM ciphertext | 8-byte tag
```

多播帧的目的 NodeID 使用 `0xFF`，实际组成员由扩展中的 `MGRP` 和 `MPAN.group_id` 路由。

AAD 按规范化字节序列绑定：

```text
domain | sender NodeID | receiver NodeID | HomeID u32 BE |
message length u16 BE | Sequence Number u8 | key bits u8 | kind u8 |
extension length u16 BE | extension block
```

扩展块首字节是 S2 key bits；后续为 TLV：

- `0x01 SPAN`：16 字节单播预置随机量/DRBG 种子。
- `0x02 MPAN`：1 字节 group ID + 16 字节内部 MPAN 状态。
- `0x03 MGRP`：1 字节多播组 ID。
- `0x04 MOS`：1 字节多播失步标志。
- TLV tag 的 `0x80` 表示 critical；未知 critical TLV 在密码验签前拒绝。

## 状态与安全语义

- 单播 SPAN：`NoSpan -> WaitNonceReport -> SpanEstablished`；重复完成或已建立后重新开始会返回 `SpanStateInvalid`。
- 多播 MPAN：`Absent -> Synchronizing -> Established`；MOS 帧携带新 MPAN 时，接收端用候选 MPAN 派生 CCM nonce，认证成功后才提交新 DRBG/序号窗状态。
- 等级防降级：每个有向会话维护 high-water level，同时端点可配置最低等级；更低等级帧即使 CCM 合法也返回 `LevelDowngrade`。
- 序号防重放：8 位序号窗按模 256 处理回绕，位图记录窗口内乱序和重复帧；CCM 失败时恢复序号窗和 DRBG 快照。
- 原子性：验签事务先快照序号窗和 DRBG，再派生 nonce 并执行 CCM；任何认证失败都会恢复，不提交序号、DRBG、SPAN/MPAN 或安全等级高水位。
- 跨 HomeID：帧中的 32 位 HomeID 与端点配置不一致时直接返回 `HomeIdMismatch`，不进入会话或密码状态推进。

## 最小使用示例

```cpp
s2::S2Endpoint gateway(s2::S2EndpointConfig{0x12345678U, 1});
gateway.setKey(s2::SecurityLevel::AccessControl, access_key);
gateway.installUnicastSpan(1, 2, span_secret, s2::SecurityLevel::AccessControl);

s2::ByteVector plaintext = {'h', 'e', 'l', 'l', 'o'};
s2::ByteVector wire;
auto status = gateway.sealUnicast(2, s2::SecurityLevel::AccessControl,
                                  s2::ByteSpan(plaintext), wire);

s2::S2Endpoint device(s2::S2EndpointConfig{0x12345678U, 2});
device.setKey(s2::SecurityLevel::AccessControl, access_key);
device.installUnicastSpan(1, 2, span_secret, s2::SecurityLevel::AccessControl);

s2::ByteVector recovered;
status = device.openFrame(s2::ByteSpan(wire), recovered);
```

测试中的 `tests/test_helpers.hpp` 展示了双端点、多播组和确定性密钥的完整装配方式。该组件聚焦帧安全与状态机；真实 Z-Wave 入网中的 ECDH、CKDF 密钥派生和命令类握手可在其上层接入已配置的 S2 密钥。

## 验证结果

- `s2_crypto_tests`：AES-128 已知答案、RFC 3610 CCM Vector #1、CTR_DRBG 已知输出与快照恢复通过。
- `s2_protocol_tests`：AAD 各字段篡改、SPAN 状态机、三级升降级、跨 HomeID、未知 critical 扩展和原子回滚通过。
- `s2_wrap_resync_tests`：`254/255/0/1` 与 40 帧回绕、重放拒绝、MOS+MPAN 重协商、损坏帧回滚重试和 SPAN 重同步通过。
- 常规 CMake/CTest 与 AddressSanitizer + UndefinedBehaviorSanitizer 构建均全部通过。
