# EAP-TEAP 内层仲裁与复合密钥绑定库

纯 C++17、零第三方依赖的 EAP-TEAP（RFC 7170）服务端内层 TLV 仲裁库。它提供
EAP/TEAP 帧校验、受控分片重组、严格 TLV 解析、RFC 7170 第 5 节复合密钥链、
Crypto-Binding 核验，以及串行多轮内层认证状态机。

## 能力范围

- 大端序校验 EAP `Code/Identifier/Length/Type=55` 与 TEAP `Flags/Version=1/Reserved`。
- 解析 `L=0x80`、`M=0x40`、`S=0x20`；仅允许首个分片携带 `L`，拒绝非分片置 `L`。
- 受控重组：限制总长度，检查声明长度、实际拼接长度、分片顺序和结束条件。
- TLV 线格式：1 位 `M`、1 位保留 `R`、14 位 `Type`、16 位 `Length`。
- 覆盖 `Result(3)`、`NAK(4)`、`Error(5)`、`Identity-Type(2)`、`EAP-Payload(9)`、
  `Intermediate-Result(10)`、`Crypto-Binding(12)`、`Basic-Password-Auth(13/14)`。
- 拒绝截断 TLV、尾随残字节、保留位异常以及 `M=1` 的未知 TLV。
- 使用宿主可注入的 `HMAC-SHA256` 回调；未注入时使用库内自带 SHA-256/HMAC-SHA-256。
- 从外层种子 `S-IMCK[0]` 和每轮 `MSK/EMSK` 递推 `IMCK[j]`、`S-IMCK[j]`、`CMK[j]`。
- 核验 Crypto-Binding 的版本、Received Version、Sub-Type、Flags 策略级别、32 字节 Nonce。
- 将两个 20 字节 MAC 域清零后，按 RFC 7170 顺序拼接 CB TLV、EAP Type 和双侧 Outer TLV，
  重算 EMSK/MSK Compound MAC，并使用常量时间比较。
- `TeapArbiter` 强制每轮先产生/校验 `Intermediate-Result(Success)` 与双向
  Crypto-Binding，再允许进入下一轮或最终 `Result(Success)`；拦截跳步、重放和版本降级。

## 目录

- `include/teap/`：公共 C++17 头文件。
- `src/`：库实现，编译为 `teap_core` 静态库和 `teap::teap` CMake 别名。
- `tests/test_teap.cpp`：无外部测试框架的单元测试，由 CTest 注册。

## 构建与测试

```sh
cmake -S . -B build -DTEAP_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/teap_tests
```

仅嵌入库时可关闭测试：

```sh
cmake -S . -B build -DTEAP_BUILD_TESTS=OFF
cmake --build build
```

目标要求 C++17，不链接 OpenSSL 或其他第三方库。

## 服务端集成示例

```cpp
#include "teap/teap.hpp"

using namespace teap;

SessionOuterContext outer;
outer.seed_s_imck0 = host_s_imck0_seed;      // S-IMCK[0]
outer.server_outer_tlvs = server_outer_tlv_bytes;
outer.peer_outer_tlvs = peer_outer_tlv_bytes;
outer.hmac = host_hmac_sha256_callback;       // 可选；为空时使用内置实现

ArbiterConfig config;
config.binding.requirement = BindingRequirement::EmskAndMsk;

TeapArbiter arbiter(outer, config);

RoundKeyMaterial keys;
keys.msk = inner_eap_msk;   // 每轮内层 EAP 导出的 MSK
keys.emsk = inner_eap_emsk; // 每轮内层 EAP 导出的 EMSK

RoundChallenge challenge;
Status started = arbiter.begin_round(keys, challenge_nonce, challenge);
if (!started.ok()) {
    // 记录并终止本轮认证
}

// challenge.server_tlv_stream 包含 Intermediate-Result(Success)
// 与服务端 Crypto-Binding Request，可封装进 TEAP/EAP 帧发送。

PeerArbitrationDecision decision;
Status verified = arbiter.process_peer_tlv_stream(peer_tlv_stream, decision);
if (!verified.ok()) {
    // 例如 MacMismatch、MissingCryptoBinding、NonceReplay、
    // CryptoBindingVersionMismatch、CryptoBindingPolicy 或 UnknownMandatoryTlv。
}

// verified.ok() 且 decision.round_completed 后，才可推进下一轮或发送最终 Result。
```

帧级拆包和重组可独立使用：

```cpp
TeapPacket packet;
Status parsed = parse_teap_packet(wire, packet);

FragmentAssembler assembler;
Bytes complete_tlv_message;
Status reassembled = assembler.feed_wire(fragment_wire, complete_tlv_message);

TlvMessage tlvs;
Status tlv_status = parse_tlv_stream(complete_tlv_message, tlvs);
```

## 安全测试覆盖

单元测试包含 15 个测试用例、130 余项断言，重点覆盖：

- 两轮内层认证均完成 EMSK+MSK 双绑定后放行。
- 跨隧道拼接的 Crypto-Binding 使用错误 `S-IMCK`/Outer TLV 上下文时 MAC 失配。
- 合法 CB 的 Outer TLV、MAC 域或 CMK 被篡改后校验失败。
- 仅发送 `Intermediate-Result(Success)` 与伪造 `Result(Success)`、缺少 CB 时拒绝。
- 强制 `EmskAndMsk` 策略下，Flags 仅声明 MSK 时拒绝。
- Crypto-Binding `Received Version` 被改为 0 时拒绝版本降级。
- 同一 Nonce 重放、Nonce 不匹配均拒绝。
- 未知 `M=1` TLV、截断 TLV、尾随字节、保留位异常均拒绝。
- 分片总长越界、无首片续片、重组中再次携带 `L`、最终长度不一致均拒绝。
- SHA-256/HMAC-SHA-256 使用 RFC 4231 已知向量验证。

## 线格式说明

Crypto-Binding TLV 的 Value 固定为 76 字节：

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 1 | Version，固定为 1 |
| 1 | 1 | Received Version，必须等于协商版本 |
| 2 | 1 | Sub-Type：0=Request，1=Response |
| 3 | 1 | Flags：0=Zero-MSK，1=EMSK，2=MSK，3=Both |
| 4 | 32 | Nonce |
| 36 | 20 | EMSK Compound MAC |
| 56 | 20 | MSK Compound MAC |

Compound MAC 输入为：完整 Crypto-Binding TLV（两个 MAC 域清零）
|| 单字节 EAP Type `0x37`
|| 首个服务器到对等体 TEAP 消息中的 Outer TLV
|| 首个对等体到服务器 TEAP 消息中的 Outer TLV。
