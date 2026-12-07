# NAC 设备身份核验库（IDevID / LDevID）

面向企业网络准入控制（NAC）宿主的 C++17 静态库。库仅使用 C++ 标准库，不链接任何密码学库；X.509 签名校验通过宿主注入的回调完成。实现依据 IEEE 802.1AR 与 RFC 4108，覆盖严格 DER 解析、硬件模块名提取、有效期与 KeyUsage 裁决、本地信任根锚定以及已登记硬件绑定。

## 核心行为

- 自实现严格 DER TLV/长度/OID/BIT STRING/时间解析，拒绝非最短长度编码、不定长编码、非最短 OID/INTEGER、截断输入和尾部多余字节。
- 解析 X.509 v3 证书中的：
  - `subjectAltName`（OID `2.5.29.17`）内 `otherName` 的 `id-on-hardwareModuleName`（OID `1.3.6.1.5.5.7.8.4`）；
  - `HardwareModuleName ::= SEQUENCE { hwType OBJECT IDENTIFIER, hwSerialNum OCTET STRING }`；
  - `notBefore` / `notAfter`，支持严格 `UTCTime` 与 `GeneralizedTime`；
  - `keyUsage`（OID `2.5.29.15`）位串与 critical 标记；
  - TBS 精确 DER、签名算法、签名值、签发者/主体 Name、SubjectPublicKeyInfo 和扩展结构。
- IDevID 裁决：
  - `notAfter` 必须是 GeneralizedTime 内容 `99991231235959Z`；
  - 必须包含硬件模块名；
  - 默认要求 `digitalSignature`，并拒绝 `keyCertSign` / `cRLSign` 等 CA/CRL 签发用途；
  - 经工厂信任锚与宿主验签回调验证；
  - 仅允许在 `AccessPhase::InitialBootstrap` 阶段使用。
- LDevID 裁决：
  - `notAfter` 必须是有限时间，并按策略中的当前时间检查有效期窗口；
  - 永久 IDevID 即使被传入 LDevID 接口也返回 `idevid_masquerade_as_ldevid`；
  - 签发者 Name 必须匹配已配置的本地信任根，并由宿主回调验证签名；
  - KeyUsage 默认要求 `digitalSignature` 且禁止 CA/CRL 签发位；
  - `hwType` OID 与 `hwSerialNum` 字节串必须与 `RegisteredHardware` 注册表逐字节一致。
- 所有拒绝均返回稳定的 `VerificationOutcome.code`，例如 `malformed_der`、`idevid_permanent_not_after_required`、`idevid_masquerade_as_ldevid`、`ldevid_expired`、`issuer_not_anchored`、`signature_verification_failed`、`key_usage_forbidden_purpose`、`hardware_serial_mismatch`。

## 目录

- `include/nac/der.hpp`：严格 DER、`ByteSpan`、`Reader`、OID 编解码。
- `include/nac/device_identity.hpp`：公共模型、回调、策略、核验函数与 `DeviceIdentityVerifier`。
- `src/der.cpp`：DER/OID 实现。
- `src/device_identity.cpp`：X.509 提取与 IDevID/LDevID 裁决。
- `tests/test_device_identity.cpp`：无第三方框架的单元测试，内含确定性 DER 证书构造器和测试用签名回调。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接运行测试二进制：

```sh
./build/nac_device_identity_tests
```

测试覆盖两类凭证的接受路径、阶段隔离、IDevID 冒充 LDevID、序列号/hwType 篡改、KeyUsage 越权、过期/未生效、错误信任根、坏签名、缺失回调、畸形 DER、非最短长度走私和非最短 OID。

## 宿主集成

将本仓库作为 CMake 子目录，或安装后链接 `nac::device_identity`：

```cmake
add_subdirectory(path/to/Pair-wise-GSB)
target_link_libraries(host PRIVATE nac::device_identity)
```

最小调用示例：

```cpp
#include <nac/device_identity.hpp>

using namespace nac::identity;

Policy policy;
policy.now = DateTime::parse_compact_utc("20261208120000Z");

DeviceIdentityVerifier verifier(policy);
verifier.set_signature_callback([](const SignatureInput& input) -> bool {
    // 宿主在此调用 mbedTLS/OpenSSL/TPM/厂商 SDK。
    // input.signed_tbs 是被签名的完整 tbsCertificate DER；
    // input.signature 是 certificate signatureValue；
    // input.issuer_public_key / issuer_certificate_der 来自匹配的信任锚。
    return host_verify_x509_signature(input);
});

verifier.add_local_anchor(TrustAnchor{local_root_der, "nac-local-root"});
verifier.register_hardware(RegisteredHardware{
    "1.3.6.1.4.1.12345.1.1",
    {0xDE, 0xAD, 0xBE, 0xEF, '-', '0', '0', '1'}});

VerificationOutcome result =
    verifier.verify(leaf_certificate_der,
                    AccessPhase::EnrolledNetworkAccess);

if (!result.accepted) {
    // result.code / result.message 可用于 NAC 拒绝原因与审计日志。
}
```

初始入网引导使用 `AccessPhase::InitialBootstrap`，并通过 `add_factory_anchor` 配置工厂根；已入网认证使用 `AccessPhase::EnrolledNetworkAccess` 和本地根及硬件注册表。库只接收原始 DER 证书；PEM 输入应由宿主先完成 Base64 解码。

## 测试签名说明

单元测试中的证书由测试代码自己的 DER 构造器生成，签名字段使用确定性 FNV-1a 测试摘要，仅用于验证 DER 边界、TBS 精确字节传递和裁决分支；它不是密码学签名方案。真实签名验证必须由宿主注入的回调完成。
