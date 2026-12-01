# sshv — 零依赖 C++17 SSHv2 握手核验库

面向堡垒机与云端 SSH 接入网关的数据面，`sshv` 是一套无任何第三方依赖的 C++17 协议核验库，可直接嵌入代理数据面解析原始 TCP 字节流，彻底阻断 Terrapin（CVE-2023-48795）前缀截断攻击、弱算法降级与畸形报文解析漏洞。库按 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译。

## 原始任务规格

堡垒机与云端 SSH 接入网关在终结或审计外部 SSHv2 连接握手阶段时，需要一套可嵌入代理数据面的零外部依赖 C++17 协议核验库（按 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译），直接解析原始 TCP 字节流，彻底阻断 Terrapin（CVE-2023-48795）前缀截断攻击、弱算法降级与畸形报文解析漏洞。库须实现：

1. 严格解析 SSH 版本标识行（`SSH-2.0-...`，限制总长 ≤ 255 字节、禁止前置非协议垃圾行过多引发 DoS，拒绝 `SSH-1.x` 降级）以及原始 SSH 二进制报文帧（4 字节大端 `packet_length`、1 字节 `padding_length`、payload、random padding），校验 `padding_length >= 4`、`packet_length` 不超出最大包长且 `(4 + packet_length)` 为分组块大小的整数倍（至少 8 字节对齐）。
2. 解析 `SSH_MSG_KEXINIT (20)` 中的 10 个逗号分隔算法名称列表，拦截客户端或服务端包含被禁用的弱算法（`diffie-hellman-group1-sha1`、`ssh-dss`、`arcfour*`、`*-cbc`、`hmac-md5*`），并识别双方是否共同支持严格密钥交换伪算法 `kex-strict-c-v00@openssh.com` 与 `kex-strict-s-v00@openssh.com`。
3. 完整实现 Strict KEX 状态机防御 Terrapin 攻击：一旦启用严格模式，强制要求首条二进制报文（序列号 0）必须为 `SSH_MSG_KEXINIT`，在收到 `SSH_MSG_NEWKEYS (21)` 前严禁夹带任何 `SSH_MSG_IGNORE (2)`、`SSH_MSG_DEBUG (4)`、`SSH_MSG_UNIMPLEMENTED (3)` 或乱序消息（一经出现立即断开连接），在 `NEWKEYS` 后强制将收发序列号归零，并校验协商了 `ext-info-c`/`ext-info-s` 后首条加密消息 `SSH_MSG_EXT_INFO (7)` 未被静默剥离。
4. 编写单元测试覆盖合规 Strict KEX 握手、Terrapin 在 KEXINIT 前/中插入 `SSH_MSG_IGNORE` 截断攻击拦截、非对齐填充拒绝、`SSH-1.99` 弱算法降级拦截与序列号归零校验。

## 目录结构

- `include/sshv/error.hpp` — 错误码、SSH 消息号、Strict/ext-info 伪算法标记与硬性限额。
- `include/sshv/byte_io.hpp` — 大端读写器与非持有型 `ByteView`。
- `include/sshv/version.hpp`、`src/version.cpp` — 版本标识行严格解析与流式扫描器（≤255 字节、前置垃圾行数量/总量限制、拒绝 `SSH-1.x`）。
- `include/sshv/packet.hpp`、`src/packet.cpp` — 二进制帧流式解析与合规帧构造器（`padding_length>=4`、最大包长、`(4+packet_length)` 块对齐）。
- `include/sshv/namelist.hpp`、`src/namelist.cpp` — 10 个逗号分隔算法列表的解析/编码与标记查找。
- `include/sshv/policy.hpp`、`src/policy.cpp` — 弱算法规则集（`diffie-hellman-group1-sha1`、`ssh-dss*`、`arcfour*`、`*-cbc`、`hmac-md5*`）与双方 Strict/ext-info 协商判定。
- `include/sshv/kexinit.hpp`、`src/kexinit.cpp` — `SSH_MSG_KEXINIT (20)` 结构解析与编码。
- `include/sshv/strict_kex.hpp`、`src/strict_kex.cpp` — Strict KEX 状态机：首包必须 KEXINIT、NEWKEYS 前禁 `IGNORE(2)/DEBUG(4)/UNIMPLEMENTED(3)` 与乱序、NEWKEYS 后收发序列号归零、`EXT_INFO(7)` 存活校验。
- `include/sshv/inspector.hpp`、`src/inspector.cpp` — 面向数据面的顶层门面 `HandshakeInspector`，按方向喂原始字节并接收解密后消息事件。
- `tests/test_sshv.cpp` — 零依赖单元测试（24 个用例 / 318 项断言），覆盖任务要求的全部攻击与合规场景。

## 构建与测试

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/sshv_tests
```

不使用 CMake 时，可用任务指定的严格标志直接编译：

```bash
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  src/error.cpp src/version.cpp src/packet.cpp src/namelist.cpp \
  src/policy.cpp src/kexinit.cpp src/strict_kex.cpp src/inspector.cpp \
  tests/test_sshv.cpp -o sshv_tests && ./sshv_tests
```

## 快速使用

```cpp
#include "sshv/sshv.hpp"

sshv::HandshakeInspector inspector;  // 可用 sshv::InspectorConfig 调整限额/策略

// 代理数据面把每个 TCP 方向收到的原始字节直接喂入；返回非 Ok 即必须断连。
if (auto e = inspector.feed(sshv::Direction::Client, clientTcpBytes);
    e != sshv::Error::Ok) {
    // e.g. FirstPacketNotKexInit / ForbiddenMessageBeforeNewKeys /
    //      PaddingAlignment / VersionDowngrade / WeakAlgorithmDetected
    tearDownConnection(sshv::errorToString(e));
}
if (inspector.feed(sshv::Direction::Server, serverTcpBytes) != sshv::Error::Ok) {
    tearDownConnection(...);
}

// NEWKEYS 之后报文已加密：终结式网关把 crypto 层解密出的消息类型与
// 认证序列号回灌，库据此校验 Strict 序列号归零与 EXT_INFO 未被剥离。
inspector.observeEncrypted(sshv::Direction::Client,
                           sshv::SSH_MSG_EXT_INFO, /*seq=*/0);
inspector.finalize();  // 可选：强制 requireStrictKex 与 EXT_INFO 到达检查
```

各层也可独立使用：`sshv::parseVersionLine`、`sshv::VersionScanner`、
`sshv::PacketFramer`、`sshv::parseKexInit`、`sshv::AlgorithmPolicy::inspect`、
`sshv::evaluateNegotiation` 与 `sshv::StrictKexMachine`。

## 需求与测试映射

- 版本行/帧校验与 DoS 限额：`version_line_strict_parsing`、`version_scanner_limits_and_streaming`、`packet_frame_validation`、`packet_builder_alignment_roundtrip`、`inspector_misaligned_padding_rejected`。
- `SSH-1.99`/`SSH-1.x` 降级拦截：`version_line_strict_parsing`、`inspector_ssh199_downgrade_intercepted`。
- 十列表与弱算法：`name_list_parsing`、`weak_algorithm_policy`、`kexinit_parse_encode_roundtrip`、`inspector_weak_algorithms_blocked`。
- 合规 Strict KEX：`strict_machine_compliant_handshake`、`inspector_compliant_strict_handshake`、`inspector_chunked_streaming`。
- Terrapin KEXINIT 前/中插入 `IGNORE`（含 `DEBUG`/`UNIMPLEMENTED`）拦截：`strict_machine_terrapin_before_kexinit`、`strict_machine_forbidden_after_kexinit`、`inspector_terrapin_ignore_before_kexinit`、`inspector_terrapin_ignore_during_kexinit`。
- 非对齐/短填充/超长包拒绝：`packet_frame_validation`、`inspector_misaligned_padding_rejected`。
- NEWKEYS 后序列号归零：`strict_machine_order_and_sequence`、`inspector_sequence_reset_verification`。
- `ext-info-c/s` 后首条 `EXT_INFO(7)` 防剥离：`strict_machine_ext_info_checks`、`inspector_ext_info_stripped_and_missing`。
- 严格模式强制开关与标记位置语义：`inspector_require_strict_config`、`negotiation_marker_position_semantics`、`strict_machine_legacy_non_strict_mode`。

## 设计说明

- 严格模式由双方 KEXINIT 的 `kex-strict-c-v00@openssh.com`（客户端，按 OpenSSH 约定位于 `kex_algorithms` 首位）与 `kex-strict-s-v00@openssh.com`（服务端）共同启用；`HandshakeInspector::strictActive()` 报告联合协商结果，`Negotiation::strictMarkersFirst()` 报告首位置约定。
- 首条二进制报文（序列号 0）必须为 KEXINIT 是所有 SSH-2.0 握手的协议不变量，库无条件执行，因此 KEXINIT 前注入的 `IGNORE/DEBUG/UNIMPLEMENTED` 会在状态机入口即被拦截（`FirstPacketNotKexInit`）。
- NEWKEYS 前的 `IGNORE/DEBUG/UNIMPLEMENTED` 与窗口外/乱序消息在 Strict 契约下立即判定致命错误（`ForbiddenMessageBeforeNewKeys` / `UnexpectedMessageOrder` / `SequenceDiscontinuity`）；状态机进入致命态后后续事件均返回同一错误，保证数据面“一经出现立即断开”。
- NEWKEYS 后每个方向的新纪元序列号强制从 0 开始（`SequenceNotReset` 校验）；若该方向协商了 `ext-info-c`/`ext-info-s`，NEWKEYS 后的第一条解密消息必须是 `SSH_MSG_EXT_INFO (7)`，否则判定为被剥离（`ExtInfoStripped`）或流结束仍未到达（`ExtInfoMissing`）。
- 解析器全部采用有界缓冲与显式长度校验：版本行 ≤255、前置行 ≤16 行且 ≤4096 字节、`packet_length` 默认上限 256 KiB（可配置），所有整数转换均显式 `static_cast`，在 `-Wconversion` 下无告警。
