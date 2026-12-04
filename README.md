# EAP-FAST PAC / Crypto-Binding C++17 认证库

面向企业无线 AAA 服务端的纯标准库 C++17 实现，无第三方依赖。库内置
SHA-256、HMAC-SHA-256、TLS/T-PRF 和 AES-128-GCM，实现 RFC 4851 /
RFC 5422 结构下的 PAC-Opaque 解封、PAC 属性校验、Crypto-Binding
复合认证以及防跳过/重放/隧道拼接状态机。

## 能力

- EAP-FAST TLV：解析 14 位 Type、强制位 `M`、保留位 `R` 和 16 位长度；
  拒绝置位的 `R`、截断载荷和未知强制 TLV。
- PAC：以主密钥分离出的 AES-128-GCM 密钥认证解封 PAC-Opaque；解析
  顶层或 `PAC-Info` 内的 `PAC-Key`、`A-ID`、`I-ID`、`PAC-Lifetime`
  和可选 `A-ID-Info`；拒绝篡改、过期和 A-ID 错配。
- Crypto-Binding：按 60 字节 TLV（Type 12、payload 56 字节）生成
  Request/Response，使用 32 字节 Nonce 与 20 字节 Compound-MAC。
- 密钥层次：`S-IMCK[0] = session_key_seed`，每个内层 MSK 经
  T-PRF 迭代生成 60 字节 IMCK；前 40 字节为下一轮 S-IMCK，末 20
  字节为 CMK。
- 会话状态机：只有 `start -> tunnel_established ->
  awaiting_crypto_binding -> authenticated` 路径可以成功；仅含
  Result TLV 的载荷不能认证。
- 攻击拦截：Nonce 挑战一次性消费；同一响应重放失败；跨 TLS 会话
  拼接响应因 S-IMCK/CMK 不同而失败。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试包含 SHA-256、RFC 4231 HMAC、NIST AES-128-GCM（含 AAD）、TLV
边界、PAC 解封/篡改/过期/A-ID 错配、Crypto-Binding MAC、Nonce
重放和隧道劫持场景。库目标为 `eapfast::eapfast`。

## 快速使用

```cpp
#include "eapfast/eapfast.hpp"

using namespace eapfast;

Bytes master_key = /* 至少 16 字节，建议 32 字节 */;
PacServer pac_server(master_key);

PacCredential credential;
credential.pac_key = /* 32 字节 */;
credential.authority_id = /* A-ID */;
credential.identity = /* I-ID */;
credential.expires_at_unix = 2000000000U;
Bytes opaque = pac_server.seal(credential);

EapFastServerSession session(pac_server, credential.authority_id, now_unix);
session.establish_tunnel(opaque, tls_session_key_seed /* 40 字节 */,
                         client_random /* 32 字节 */,
                         server_random /* 32 字节 */);

Bytes request = session.inner_authentication_success({inner_msk});
// request 放入受 TLS 保护的内层响应路径交给 peer。
// peer 返回含 Crypto-Binding Response 的受保护 TLV 载荷：
session.complete_with_crypto_binding(protected_tlv_payload);

const CompoundKeys& keys = session.compound_keys();
```

`EapFastServerSession` 保存 Phase 1 PAC 会话状态，`PacServer` 必须
比它存活更久。`session_key_seed` 来自 TLS 导出值，必须为 40 字节；
`Session-Id` 按 RFC 4851 生成为
`0x2b || client_random || server_random`。

## 线格式

### EAP-FAST TLV

```text
0        1        2        3
+--------+------------------+------------------+
|M|R|       Type (14)       |    Length (16)   |
+--------+------------------+------------------+
|                    Value ...                   |
```

### Crypto-Binding TLV

TLV 类型为 12，强制 `M` 位必须为 1，长度固定为 56：

```text
Version(1) | Reserved(1)=0 | ReceivedVersion(1) | SubType(1)
Nonce(32) | Compound-MAC(20)
```

Request 的 SubType 为 0，Nonce 最低位为 0；Response 的 SubType 为 1，
Nonce 与请求相同但最低位置 1。Compound-MAC 的计算输入为整个
Crypto-Binding TLV 且将 MAC 字段清零，输出为
`HMAC-SHA-256(CMK, buffer)` 的前 20 字节。

### PAC-Opaque v1

RFC 将 PAC-Opaque 内部格式留给发行服务器。本库采用服务端私有格式：

```text
Version(1)=1 | Reserved(1)=0 | PlaintextLength(2) | Nonce(12)
Ciphertext(PlaintextLength) | GCM-Tag(16)
```

前 4 字节作为 GCM AAD。加密密钥由
`HMAC-SHA-256(master_key, "EAP-FAST PAC-Opaque encryption key v1")`
的前 16 字节得到。明文是 PAC 属性的串联：

- `PAC-Key`（type 1，32 字节）
- `PAC-Info`（type 9，内部包含 A-ID type 4、I-ID type 5、
  PAC-Lifetime type 3、可选 A-ID-Info type 7）

`PAC-Lifetime` 按 UNIX UTC 绝对到期时间解释。

## 密码配置说明

项目要求使用 SHA-256 / HMAC-SHA-256 密码栈。RFC 4851 的 TLV 结构、
Nonce 规则、IMCK 迭代方式和 20 字节 Compound-MAC 均被保留；T-PRF
使用 HMAC-SHA-256 并将输出长度按 RFC 规则编码进 PRF 输入。历史
EAP-FAST 实现若仍使用 SHA-1 T-PRF/HMAC，则不能与该密码配置直接互通。
