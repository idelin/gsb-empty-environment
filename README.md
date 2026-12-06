# PTPv2.1 Prong A 安全校验库

面向 IEEE 1588-2019 第 16.14 节 PTP Integrated Security Mechanism（Prong A）的
纯 C++17 标准库实现。库不依赖 OpenSSL、mbedTLS、Boost 或任何第三方代码，内置：

- SHA-256、HMAC-SHA256 与 HMAC-SHA256-128（截断 16 字节）。
- AES-128 块密码与 AES-128-GMAC（含 GHASH，支持 12 字节标准 IV）。
- 34 字节 PTPv2 通用报头解析与完整 TLV 链遍历。
- `AUTHENTICATION TLV`（`tlvType = 0x0008`）解码：SPP、`SecParamIndicator`、
  KeyID、可选 `disclosedKey`、`sequenceNo`、`RES` 和末尾 ICV。
- Immediate Security Processing 与 Delayed Security Processing（哈希链披露）。
- 按 `(domainNumber, sourcePortIdentity, messageType, SPP)` 隔离的 16 位 sequenceId
  有界模回绕滑动窗口。
- 未知 SPP/域、ICV 截断降级、重放、回绕、跨域串用、明文主时钟抢占、提前披露和
  哈希锚定失败等拒绝路径。

## 目录结构

```text
include/ptp_security/             公共头文件
src/                             密码、协议解析、窗口和安全引擎实现
tests/test_ptp_security.cpp      170+ 项检查的完整单元测试
examples/basic_verify.cpp        HMAC 即时验签与明文 Announce 拒绝示例
CMakeLists.txt                   静态库、测试和示例构建
```

## 构建与测试

要求支持 C++17 的编译器（Apple Clang、Clang 或 GCC）和 CMake 3.16+。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/ptp_prong_a_demo
```

仅构建库：

```bash
cmake -S . -B build -DPTP_SECURITY_BUILD_TESTS=OFF -DPTP_SECURITY_BUILD_EXAMPLES=OFF
cmake --build build
```

测试包含 RFC 4231 HMAC 向量、FIPS AES-128 块向量、独立计算的 AES-GMAC 向量、
65535 到 0 回绕、伪造 Announce、ICV 截断、跨域、即时/延迟双模式和哈希链异常。

部分 macOS 沙箱中的 `/usr/bin/ar` 可能是未配置 `xcode-select` 的占位程序。
`CMakeLists.txt` 会在检测到 `/Library/Developer/CommandLineTools/usr/bin/ar` 时
自动使用该归档器；也可手动传入 `-DCMAKE_AR` 和 `-DCMAKE_RANLIB`。

## PTP 通用报头布局

解析器按网络字节序读取固定 34 字节报头：

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 1 | `transportSpecific`（高 4 位）与 `messageType`（低 4 位） |
| 1 | 1 | `versionPTP`，本库要求为 2 |
| 2 | 2 | `messageLength` |
| 4 | 1 | `domainNumber` |
| 5 | 1 | 保留字节 |
| 6 | 2 | `flagField` |
| 8 | 8 | `correctionField`（原始 64 位补码） |
| 16 | 4 | 报头保留 |
| 20 | 8 | `sourcePortIdentity.clockIdentity` |
| 28 | 2 | `sourcePortIdentity.portNumber` |
| 30 | 2 | `sequenceId` |
| 32 | 1 | `controlField` |
| 33 | 1 | `logMessageInterval` |

TLV 链从消息特定固定体之后开始。库内置 Announce（29 字节消息体）、Sync、
Follow_Up（10 字节时间戳）、Delay/Pdelay 响应（20 字节）等长度；对于 Management
或简化的报头直挂 TLV 帧，也会回退到偏移 34 尝试完整链校验。

## Authentication TLV 布局

PTP TLV 的 `lengthField` 表示 TLV 值长度，不包含前面的 4 字节 `tlvType` 和
`lengthField`。本库按 Prong A 字段顺序解码：

```text
tlvType                u16 = 0x0008
lengthField            u16
SPP                    u8   Security Parameter Pointer，范围 0..255
secParamIndicator      u8   标志位
keyID                  u32
disclosedKey           可变，indicator bit 0x04 置位时存在
sequenceNo             可选，indicator bit 0x02 置位时存在
RES                    可选，indicator bit 0x01 置位时存在
ICV                    末尾，本库两个算法画像均使用 16 字节 ICV
```

ICV 覆盖 ICV 字段之前的完整 PTP 报文前缀，包含 34 字节报头、消息体、其他 TLV
以及 Authentication TLV 的类型、长度和安全参数前缀。验签使用常量时间比较。

AES-128-GMAC 的 12 字节 IV 在默认安全画像中由
`(domainNumber, SPP, messageType, sourcePortIdentity, sequenceId, keyID)` 经
SHA-256 派生；封包时也可通过 `SealOptions::gmac_iv` 显式传入 IV。

## 即时安全处理

```cpp
#include "ptp_security/ptp_security.hpp"
using namespace ptpsec;

PtpSecurityEngine sender;
PtpSecurityEngine receiver;

SecurityAssociation sa;
sa.domain_number = 0;
sa.spp = 7;
sa.algorithm = MacAlgorithm::HmacSha256_128;
sa.icv_length = 16;
sa.keys.push_back(KeyMaterial{1, fromHex("000102030405060708090a0b0c0d0e0f")});

sender.keyStore().addSecurityAssociation(sa);
receiver.keyStore().addSecurityAssociation(sa);

PortIdentity source;
source.clock_identity = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
source.port_number = 1;

PtpPacketBuilder builder(
    static_cast<std::uint8_t>(PtpMessageType::Announce), 0, 1, source);
builder.messageBody(PtpPacketBuilder::announceBody());

SealOutcome sealed = sender.sealPacket(builder, SealOptions{7, 1});
if (!sealed.ok) { /* 配置或长度错误 */ }

VerifyResult result = receiver.verifyImmediate(sealed.packet);
if (result.status != Status::Ok || !result.authenticated) {
    // result.reason 给出具体拒绝原因。
}
```

AES-GMAC 只需把 `sa.algorithm` 改为 `MacAlgorithm::Aes128Gmac`，并确保密钥为
16 字节；单元测试覆盖自动 IV、显式 IV 和篡改拒绝。

## 延迟密钥披露

延迟模式分两阶段：

1. `submitDelayed(packet, slot)` 完成解析、SPP/域/ICV 长度和待决重复检查，缓存
   报文的 SHA-256 摘要快照、待验前缀、ICV 和 GMAC IV，返回 `DelayedPending` 与 ticket。
2. 后续披露时隙调用 `processDisclosure(...)`。库先检查披露时隙，再将披露密钥按
   单向 SHA-256 链逐次哈希并与信任锚常量时间比较；锚定成功后才用披露密钥验证
   缓存 ICV，通过后提交 sequenceId 窗口并释放 `VerifyResult`。

```cpp
std::vector<ByteVector> chain = generateSha256KeyChain(3, terminal_seed);
// chain[0] 是信任锚 C0，chain[i] = H(chain[i + 1])。

ChainTrust trust;
trust.anchor = chain[0];
trust.anchor_index = 0;
trust.maximum_depth = 1024;
trust.disclosure_delay_intervals = 1;
receiver.setChainTrust(0, 20, trust);

VerifyResult pending = receiver.submitDelayed(packet, /*current_slot=*/1);

DelayedDisclosure disclosure;
disclosure.domain_number = 0;
disclosure.spp = 20;
disclosure.key_id = 1;
disclosure.key_index = 1;
disclosure.key = chain[1];
disclosure.slot = 2; // key_index + disclosure_delay_intervals

DisclosureOutcome outcome = receiver.processDisclosure(disclosure);
// outcome.results 包含释放后的验签结果；也可用 takeReleasedResult(ticket) 取走。
```

单元测试同时覆盖 HMAC 延迟链和 AES-128-GMAC 延迟链，以及过早披露、错误链锚、
待决重复、释放后重放和缓存伪造报文在披露后验签失败。

## 回放窗口与拒绝语义

`ReplayWindowRegistry` 为每个复合键维护固定容量循环槽表。16 位 sequenceId 的
模距离按有符号 16 位距离计算，因此 `65535 -> 0` 被识别为前进 1；旧序号在窗口内
仍可被精确识别为重复，超出有界窗口则返回 `SequenceOutsideWindow`。

主要状态包括：

- `UnknownSecurityAssociation`：未知 SPP，或 `(domainNumber, SPP)` 命名空间不匹配。
- `UnknownKeyId`：SPP 已注册但 KeyID 不属于该安全关联。
- `IcvTruncated` / `InvalidIcvLength`：ICV 被缩短、拉长或不符合算法画像。
- `AuthenticationFailed`：ICV 不匹配、报文被篡改或密钥错误。
- `ReplayDetected`：窗口内重复 sequenceId，或重复提交同一待决延迟报文。
- `SequenceOutsideWindow`：序号跳跃超出有界模窗口。
- `PlaintextMessageRejected`：安全策略要求 Prong A 时收到无 Auth TLV 的主时钟报文。
- `PrematureKeyDisclosure`：披露早于计划时隙。
- `KeyChainAnchorMismatch`：哈希链不能回溯到信任锚。
- `DelayedPending`：延迟报文已缓存，尚未释放校验结果。

## 宿主集成说明

- 库不执行网络 I/O，宿主负责接收 UDP/L2 帧并传入连续字节缓冲区。
- `parsePtpMessage` 使用 `messageLength` 作为已声明 PTP 长度；输入缓冲区可以包含
  额外尾部字节，但安全校验只覆盖声明报文。
- 密码比较使用常量时间函数；引擎状态不是线程安全的，多线程宿主应在
  `PtpSecurityEngine` 外层加锁，或为每个 PTP 端口/复合安全域使用独立引擎。
- 生产部署应通过安全通道分发 SPP、KeyID 和密钥链信任锚，并为每个 SPP 配置独立域、
  算法、ICV 长度和窗口容量。
