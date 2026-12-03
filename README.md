# Matter CASE Gateway C++17

零第三方依赖的 CSA Matter CASE 风格状态机、严格 Matter TLV 编解码器，以及任务定义的 TLV RCAC/ICAC/NOC 证书链与多 Fabric 隔离核验库。产品代码只使用 C++17 标准库；ECDH、ECDSA、SHA-256/HMAC/HKDF 与 AES-128-CCM 全部通过 `CryptoCallbacks` 由宿主注入。

## 目录

- `include/matter_case/error.hpp`：`ErrorCode`、`Status` 与 C++17 `Result<T>`。
- `include/matter_case/bytes.hpp`：字节视图、小端编解码、常量时间比较与拼接。
- `include/matter_case/crypto.hpp`：加密回调契约和带长度校验的包装函数。
- `include/matter_case/tlv.hpp` / `src/tlv.cpp`：严格 TLV Reader/Writer。
- `include/matter_case/cert.hpp` / `src/cert.cpp`：TLV 证书解析、链签名、Fabric/Node/CAT/有效期/约束核验与证书工厂。
- `include/matter_case/case.hpp` / `src/case.cpp`：`Sigma1`/`Sigma2`/`Sigma3`、DestinationID、S2K/S3K、双向会话密钥和发起/响应状态机。
- `tests/unit_tests.cpp`、`tests/test_crypto.hpp`、`tests/aes_ccm.hpp`：CTest 单元测试和确定性测试加密适配器。
- `CMakeLists.txt`：静态库 `matter_case` 与测试可执行文件 `matter_case_tests`。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure

# 或直接运行
./build/matter_case_tests
```

要求 CMake 3.16+ 与支持 C++17 的编译器。库本身不链接 OpenSSL、mbedTLS 或其他第三方密码库。

## 加密回调契约

宿主填充 `matter_case::CryptoCallbacks`：

- `random_bytes(uint8_t*, size_t)`：随机数。
- `sha256(ByteView)`：返回 32 字节摘要。
- `hmac_sha256(key, parts)`：返回 32 字节 HMAC。
- `hkdf_sha256(ikm, salt, info, length)`：标准 HKDF-SHA256。
- `generate_p256_keypair()`：返回 32B 私钥和 65B `0x04 || X || Y` 未压缩公钥。
- `ecdh_p256(private_key, peer_public_key)`：返回 ECDH 共享秘密。
- `ecdsa_p256_sha256_sign(private_key, message)` 与 `ecdsa_p256_sha256_verify(public_key, message, signature)`。
- `aes_128_ccm_seal(key, nonce, aad, plaintext)` 与 `aes_128_ccm_open(...)`：AES-128-CCM，测试线格式为 `ciphertext || 16B tag`。

测试适配器提供真实 SHA-256/HMAC/HKDF 和通过 FIPS-197 已知向量校验的紧凑 AES-128-CCM；P-256 ECDH/ECDSA 使用确定性测试替身，因为这些算法位于注入边界，真实实现由产品宿主提供。

## TLV 安全解析

- 解析完整控制字节：高 3 位 `TagControl` 与低 5 位 `ElementType`。
- 支持 Anonymous、Context-Specific（1B tag）、CommonProfile（LE16 tag）。
- 支持有/无符号整型、布尔、Null、UTF-8、字节串、Structure、Array、Float 与 `EndOfContainer (0x18)`。
- UTF-8 载荷执行合法性校验；字符串/字节长度按 1/2/4/8 字节宽度读取。
- 默认容器深度上限 16，元素载荷上限 4 MiB。
- Structure 内禁止重复 Context Tag；Structure 成员必须带标签，Array 直接成员必须匿名。
- 容器必须以 `EndOfContainer` 闭合；根元素后禁止尾随字节。

## CASE 协议轮廓

`Sigma1` 使用 Context Tag 1..4：

1. `initiatorRandom`：32B。
2. `initiatorSessionId`：非零 uint16。
3. `initiatorEphemeralPublicKey`：65B P-256 未压缩点。
4. `destinationId`：32B。

DestinationID 严格按任务规定复算并常量时间比较：

```text
DestinationID = HMAC-SHA256(
  IPK,
  initiatorRandom || rootPublicKey || fabricId_le64 || destinationNodeId_le64
)
```

响应方在多个已注册 Fabric/Node 上下文中逐一复算；无匹配即返回 `CrossFabric`，不会进入 Sigma2。

Sigma2/Sigma3 的派生与保护使用集中常量：

```text
T1 = SHA256(Sigma1)
S2K = HKDF-SHA256(ECDH, salt = IPK || T1, info = "NCASE_Sigma2K", length = 16)
CCM nonce = ASCII "NCASE_Sigma2N"（13B）

T2 = SHA256(Sigma1 || Sigma2)
S3K = HKDF-SHA256(ECDH, salt = IPK || T2, info = "NCASE_Sigma3K", length = 16)
CCM nonce = ASCII "NCASE_Sigma3N"（13B）

SessionMaterial = HKDF-SHA256(
  ECDH,
  salt = IPK || SHA256(Sigma1 || Sigma2 || Sigma3),
  info = "NCASE_SessionKeys",
  length = 32
)
```

前 16B 为 `initiator_to_responder`，后 16B 为 `responder_to_initiator`。

解密后的证书载荷使用 Context Tag 1=NOC、2=ICAC（可空）、3=ECDSA 签名。签名 TBS 是包含双方随机数、会话 ID、临时公钥、DestinationID 和对端证书字节的规范 TLV Structure；签名核验使用证书中的 P-256 公钥。CCM 认证失败、签名失败、转录不匹配或证书链失败都会终止状态机。

## 证书与 Fabric 隔离

任务 TLV 证书轮廓使用固定 Matter 标签：

| 标签 | 字段 | 约束 |
| --- | --- | --- |
| 2 | `sig-algo` | 仅接受 ECDSA-SHA256 标识/OID/ASCII |
| 4 | `validity` | Context 1=`notBefore`、2=`notAfter`，均为 2000-01-01 纪元秒 |
| 6 | `subjectPublicKeyInfo` | 65B 未压缩 P-256 公钥 |
| 7 | `signature` | 对剥离 tag 7 后的精确 TBS 字节签名 |
| 8 | `basic-constraints` | RCAC/ICAC 必须 `cA=true`；NOC 必须 `cA=false` |
| 9 | `key-usage` | RCAC 需 `keyCertSign`，ICAC 需 `keyCertSign`，NOC 需 `digitalSignature` |
| 17 | `matter-node-id` | NOC 必须在 `1..0xFFFFFFFFFFFFFFFD` |
| 21 | `matter-fabric-id` | 非零，RCAC/ICAC/NOC 完全一致 |
| 22 | `matter-case-auth-tag` | 支持 uint32 或 uint32 Array；至少一个 CAT 不低于 ACL 下限 |

链验证顺序为 RCAC 自签名、ICAC 由 RCAC 签名、NOC 由 ICAC（无 ICAC 时由 RCAC）签名，同时执行角色、有效期、Fabric、Node 与 CAT 策略。

## 使用示例

```cpp
matter_case::CryptoCallbacks crypto = /* 宿主真实密码回调 */;

matter_case::case_proto::LocalFabricIdentity local;
local.fabric_id = 0x1000;
local.node_id = 0x2002;
local.ipk = /* 16B IPK */;
local.root_public_key = /* 65B RCAC 公钥 */;
local.root_certificate = /* RCAC TLV */;
local.icac_certificate = /* ICAC TLV，可空 */;
local.noc_certificate = /* NOC TLV */;
local.noc_private_key = /* 32B NOC P-256 私钥 */;
local.peer_validation = matter_case::cert::ValidationOptions{};

matter_case::case_proto::InitiatorConfig initiator_config;
initiator_config.local = local;
initiator_config.responder_node_id = 0x1001;

matter_case::case_proto::CaseInitiator initiator(crypto, initiator_config);
auto sigma1 = initiator.startSigma1();

matter_case::case_proto::ResponderConfig responder_config;
responder_config.fabrics.push_back(gateway_identity);
matter_case::case_proto::CaseResponder responder(crypto, responder_config);

auto sigma2 = responder.handleSigma1(sigma1.value());
auto sigma3 = initiator.handleSigma2(sigma2.value());
auto session = responder.handleSigma3(sigma3.value().sigma3);

// session.value().session_keys 与 initiator.handleSigma2() 返回的键一致。
```

`tests/unit_tests.cpp` 演示了如何用 `tests/test_crypto.hpp` 构造两个 Fabric、RCAC->ICAC->NOC 链并驱动完整握手。

## 测试覆盖

- TLV 全类型/标签往返、CommonProfile、嵌套 Structure/Array。
- 重复 Context Tag、未闭合容器、尾随字节、超深嵌套、非法 UTF-8、不支持标签控制。
- AES-128 FIPS-197 块向量与 AES-128-CCM 往返/篡改/AAD 错误。
- RCAC->ICAC->NOC 正常链、跨 Fabric 链拦截、非法 Node ID、CAT 降级、证书签名篡改。
- 三步 CASE 握手和双向会话密钥一致性。
- DestinationID 篡改、跨 Fabric Sigma1、多 Fabric 路由匹配。
- Sigma2 密文篡改导致 CCM 认证失败、Sigma2 CAT 降级端到端拒绝、缺失回调拒绝。

本库实现任务要求的 TLV CASE/证书核验轮廓；不包含完整 X.509 ASN.1 DER 解析器或真实密码实现，这些边界按要求由调用方和注入回调承担。
