# OpenPGP 安全解析与 EFAIL 审计库

这是一个可嵌入的 C++17 静态库，面向软件供应链签名、加密邮件网关等需要处理不可信 OpenPGP 原始二进制包流的场景。库不依赖 OpenSSL、libgcrypt、zlib 或其他第三方库；SHA-1、SHA-256 以及有界 DEFLATE/ZLIB 解码均在仓库内实现。

## 防护范围

- 严格解析旧格式（Bit 6 = 0）与新格式（Bit 6 = 1）包头，包括旧格式 1/2/4 字节与不定长、新格式 1/2/5 字节与 `224..254` Partial Body Length。
- 对 Partial Body Length 的拼接段数、单包大小、流总大小设置硬上限；只允许 Literal Data、Compressed Data 和加密数据包使用不定长/部分体长度。
- 拒绝 Tag 9 `Symmetrically Encrypted Data`，直接报告 `EFAIL_UNAUTHENTICATED_SED`。
- 校验 Tag 18 SEIPD：版本 1 视为 RFC 4880 MDC 保护格式；版本 2 校验 Cipher、AEAD 模式和 Chunk Size。
- 检测多个 Literal Data 包，以及未加密明文包与加密容器的混排拼接。
- 拒绝 MD5、IDEA、3DES 等已废弃算法，含 SKESK、签名、One-Pass Signature、SEIPD v2/AEAD 头。
- 对 Compressed Data 使用有界解压，默认最多展开 16 MiB；支持 Uncompressed、ZIP/DEFLATE、ZLIB，并递归审计内部包流。BZip2 因没有内建有界解码器而拒绝。
- 解析 v4 公钥/子密钥并计算 `SHA-1(0x99 || uint16_be(len) || body)` 指纹。
- 解析 v4 签名及 Hashed/Unhashed Subpackets，强制 Key Flags、Key Expiration、Creation Time、Embedded Signature 位于 hashed 区。
- 对具备签名能力（`KeyFlags & 0x02`）的子密钥，要求 Binding Signature（`0x18`）的 hashed 区嵌入子密钥签发的 Primary Key Binding Signature（`0x19`）；并校验嵌入签名中的 Issuer Fingerprint/Key ID 指向该子密钥。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库目标为 `pgp_security`，CMake 别名 `pgp::security`，链接后安装头文件入口：

```cpp
#include <pgp/pgp.hpp>
```

安装后可在消费工程中直接使用：

```cmake
find_package(pgp_security CONFIG REQUIRED)
target_link_libraries(your_target PRIVATE pgp::security)
```

库源码使用以下严格选项构建：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## 基本用法

```cpp
#include <pgp/pgp.hpp>

#include <cstdint>
#include <vector>

std::vector<std::uint8_t> wire = /* 不可信原始字节 */;

pgp::PacketLimits limits;
limits.max_packet_body_size = 32ULL * 1024ULL * 1024ULL;
limits.max_partial_segments = 256;

auto audit = pgp::audit_message(
    pgp::ByteView(wire.data(), wire.size()), limits);
if (!audit.ok()) {
    for (const pgp::AuditFinding& finding : audit.findings) {
        // finding.code, finding.stream_offset, finding.message
    }
}

auto keyring = pgp::parse_keyring(
    pgp::ByteView(wire.data(), wire.size()), limits);
if (!keyring.ok()) {
    for (const pgp::Error& error : keyring.errors) {
        // error.code, error.offset, error.message
    }
}
```

也可以先调用 `pgp::parse_packet_stream()` 复用解析结果，再分别交给
`pgp::audit_message(const std::vector<Packet>&)` 和
`pgp::parse_keyring(const std::vector<Packet>&)`。

## 默认限制

| 配置 | 默认值 |
| --- | ---: |
| `max_packet_body_size` | 64 MiB |
| `max_stream_body_size` | 256 MiB |
| `max_partial_segments` | 1024 |
| `max_packets` | 65536 |
| `AuditOptions::max_decompressed_bytes` | 16 MiB |
| `AuditOptions::max_compression_depth` | 8 |

`max_partial_segments` 统计一个 Partial Body 包的所有拼接段，包含最后的定长段。
所有加法在 64 位无符号上下文中检查，避免长度回绕；超过 `size_t` 或预算时在分配前拒绝。

## 主要接口

- `pgp::parse_packet_stream()`：严格包头、长度、不定长与 Partial Body 解码。
- `pgp::audit_message()`：EFAIL、SEIPD、弱算法、明文/密文混排及压缩炸弹审计。
- `pgp::parse_public_key_packet()`：单个 Tag 6/14 v4 公钥解析、指纹和 Key ID 计算。
- `pgp::parse_signature_packet()`：单个 Tag 2 v4 签名与签名子包解析。
- `pgp::parse_keyring()`：公钥环关联、Hashed 区策略、子密钥 Binding 与反向后签名校验。
- `pgp::sha1()` / `pgp::sha256()`：零依赖哈希实现，供调用方复用。

`ErrorCode` 同时提供稳定错误名，例如：

```text
EFAIL_UNAUTHENTICATED_SED
EFAIL_MULTIPLE_LITERAL_PACKETS
EFAIL_PLAINTEXT_ENCRYPTED_MIX
PARTIAL_BODY_NOT_ALLOWED
BODY_TOO_LARGE
TOO_MANY_PARTIAL_SEGMENTS
COMPRESSED_DATA_LIMIT_EXCEEDED
UNHASHED_CRITICAL_SUBPACKET
MISSING_PRIMARY_KEY_BINDING_SIGNATURE
INVALID_PRIMARY_KEY_BINDING_SIGNATURE
```

## 测试覆盖

`tests/` 包含四组独立 CTest：

- SHA-1/SHA-256 标准向量。
- 合法旧/新格式包头、1/2/4/5 字节长度、不定长、多段 Partial Body、截断、超限与非法 Partial Tag。
- Tag 9 降级、SEIPD v1/v2、弱算法、多重 Literal、明文/密文混排、ZIP/ZLIB 正常流与解压炸弹预算。
- v4 指纹、Hashed Key Flags、Unhashed Key Expiration、合法反向 `0x19`、缺失反向绑定与弱哈希签名。

## 边界说明

- 本库执行协议结构、策略和绑定方向校验，不执行消息解密，也不实现 RSA/DSA/ECDSA/EdDSA 的密码学验签；`0x19` 的签发方向通过嵌入签名及其 Issuer Fingerprint/Key ID 进行绑定校验。
- 公钥/签名解析针对需求中的 v4 格式；v5/v6 公钥返回 `UNSUPPORTED_KEY_VERSION`。
- 压缩算法 3（BZip2）默认拒绝，以避免引入未受控解压路径；如需支持，应在调用方提供同等输出预算约束的解码器并扩展审计策略。
