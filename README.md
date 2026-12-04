# EAP-SAKE C++17 Library

纯 C++17、零外部依赖的 EAP-SAKE 双向认证与密钥建立实现，面向企业无线接入认证服务器宿主内嵌。库实现了 RFC 4763 的 Challenge / Confirm 双向证明、Session ID 锁步、加密封装属性、临时身份一次性消费以及失败即关闭的状态机。

## 目录

- `include/sake/eap_sake.hpp`：公共 API。
- `src/crypto.cpp`：内置 SHA-256、SHA-1、HMAC-SHA-256、HMAC-SHA-1、AES-128、AES-128-CBC。
- `src/protocol.cpp`：EAP-SAKE 报头/TLV 编解码、KDF、MIC、AES-CBC 属性封装。
- `src/state_machine.cpp`：`SakeServer` / `SakePeer` 双向状态机。
- `tests/test_sake.cpp`：密码学 KAT、完整握手和异常注入测试。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接运行 `./build/eap_sake_tests`。项目仅依赖 C++17 标准库。

## 快速使用

```cpp
#include "sake/eap_sake.hpp"

sake::Credentials credentials;
credentials.rootSecretA = sake::Bytes(16, 0x11);
credentials.rootSecretB = sake::Bytes(16, 0x22);
credentials.peerId = sake::Bytes{'p', 'e', 'e', 'r', '@', 'r', 'e', 'a', 'l', 'm'};
credentials.serverId = sake::Bytes{'a', 'a', 'a', '.', 'r', 'e', 'a', 'l', 'm'};
credentials.permanentPeerId = credentials.peerId;

std::shared_ptr<sake::TemporaryIdentityStore> temporaryIds =
    std::make_shared<sake::TemporaryIdentityStore>();
sake::SakeServer server(credentials, {}, temporaryIds);
sake::SakePeer peer(credentials);

auto challenge = server.beginChallenge();
auto challengeResponse = peer.process(challenge.outgoing);
auto confirm = server.process(challengeResponse.outgoing);
auto confirmResponse = peer.process(confirm.outgoing);
auto successAtServer = server.process(confirmResponse.outgoing);
auto successAtPeer = peer.process(successAtServer.outgoing);

if (successAtServer.status == sake::Status::Success &&
    successAtPeer.status == sake::Status::Success) {
    // server.keys().msk / emsk 可导出给下层；peer.keys() 与 server.keys() 一致。
}
```

需要服务端主动索要身份时，先调用 `server.beginIdentity()`，再把生成的 `SAKE/Identity` Request 交给 `peer.process()`。`AT_ANY_ID_REQ` 优先使用 Peer 缓存的临时身份，`AT_PERM_ID_REQ` 使用永久身份。

## 密钥派生

默认 `HashAlgorithm::Sha256` 使用 HMAC-SHA-256 执行 RFC 4763 的 KDF 结构：

```text
H(Key, Label, Msg, Counter) = HMAC(Key, Label | 0x00 | Msg | Counter)
SMS-A             = KDF-16 (Root-Secret-A, "SAKE Master Secret A", RAND_P | RAND_S)
TEK               = KDF-32 (SMS-A, "Transient EAP Key", RAND_S | RAND_P)
TEK-Auth          = TEK[0..15]
TEK-Cipher        = TEK[16..31]
SMS-B             = KDF-16 (Root-Secret-B, "SAKE Master Secret B", RAND_P | RAND_S)
Session-Key-Block = KDF-128(SMS-B, "Master Session Key", RAND_S | RAND_P)
MSK               = Session-Key-Block[0..63]
EMSK              = Session-Key-Block[64..127]
```

RFC 4763 原文的 KDF 使用 HMAC-SHA-1；为便于和标准实现互操作，库保留 `HashAlgorithm::RfcSha1` 模式。默认使用需求指定的 HMAC-SHA-256 强化模式。MIC 输出按 RFC 属性长度截取为 128 位。

MIC 覆盖两个随机数、Server ID 与 Peer ID（以 NUL 分隔）以及整条 EAP 报文，计算前将对应 `AT_MIC_S` / `AT_MIC_P` 置零。Peer 和 Server 使用不同的 MIC 标签 `Peer MIC` / `Server MIC` 及方向性随机数顺序，避免同一会话内的方向反射。

## 安全强制项

- 所有 SAKE 报文必须携带一致的 Session ID；Challenge 响应、Confirm 请求/响应均逐条核验。
- EAP Identifier 按请求/响应顺序推进；乱序、重复和已完成会话重放均失败关闭。
- 0..127 的未知 mandatory 属性直接丢弃；已知属性重复、未知 mandatory 属性注入和截断 TLV 均拒绝。
- Confirm 必须经过 `AT_MIC_S` 校验后才能解密 `AT_ENCR_DATA`；Peer 的最终 `AT_MIC_P` 校验成功后才允许 `EAP-Success`。
- Peer 未完成 Confirm 前收到 `EAP-Success` 会失败；Server 未发送 Confirm 前收到 Confirm 响应会失败。
- AES-128-CBC 使用 `TEK-Cipher`；`AT_IV` 每包新生成。解密后验证 `AT_PADDING` 必须为最后一项且内容全零。
- `AT_NEXT_TMPID` 仅在加密封装内交付。`TemporaryIdentityStore` 将已签发身份标记为一次性，重复使用返回 `AlreadyConsumed` 并终止会话。
- 会话标识不匹配、MIC 篡改、密文篡改、临时身份重放、跨会话反射均不会产生 Success 或导出新密钥。

## 测试覆盖

单元测试包含：

- SHA-256、SHA-1、HMAC 标准向量。
- AES-128 分组向量及 NIST SP 800-38A AES-128-CBC 向量。
- KDF 确定性、TEK/MSK/EMSK 长度与分离性、加密封装往返。
- Challenge、Confirm、Auth-Reject、Identity 报头及 TLV 解析。
- Peer/Server 完整双向互证和密钥一致性。
- MIC 篡改、Confirm 密文篡改、非零填充篡改。
- 重复 mandatory 属性、未知 mandatory 属性及重复加密临时身份注入。
- Session ID 反射、已完成会话重放、跳过 Confirm。
- 临时身份一次消费及重复消费拒绝。
