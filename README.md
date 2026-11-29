# OpenSSH Private Key Static Audit

可嵌入的 C++17 静态库，对 PEM 封装的 OpenSSH `openssh-key-v1` 私钥执行无解密依赖的静态安全审计。仅使用 C++ 标准库，无第三方依赖。

## 审计能力

- 仅接受一个精确匹配的 `-----BEGIN OPENSSH PRIVATE KEY-----` /
  `-----END OPENSSH PRIVATE KEY-----` 块；拒绝前后夹带内容、重复块、空行和重复边界。
- 自行实现严格 Base64：拒绝非法字符、错误长度、错误 `=` 位置及末尾非零保留位。
- 严格校验 `"openssh-key-v1\0"` 魔数，按顺序解析全部 32 位大端长度字段，并在每次读取前检查长度是否越过缓冲区；所有字段必须精确消费到缓冲区末尾。
- 默认生产策略拒绝 `ciphername="none"` / `kdfname="none"`，加密算法白名单固定为：
  - `aes256-ctr`
  - `aes256-gcm@openssh.com`
  - `chacha20-poly1305@openssh.com`
- 加密私钥仅接受 `bcrypt` KDF；解析并校验 `salt >= 16` 字节、轮次上下限及 `kdfoptions` 无尾随字节。
- 外层公钥支持：
  - `ssh-ed25519`，公钥必须精确 32 字节；
  - `ssh-rsa`，模数至少 2048 位且为奇数，指数至少 65537 且为奇数；
  - `ecdsa-sha2-nistp256` / `ecdsa-sha2-nistp384`，曲线名匹配且 SEC1 点为精确长度、未压缩 `0x04` 点。
- 明文私钥段校验长度为 8/16 块长的正整数倍、双 `checkint` 一致、私钥记录数与外层一致、每条私钥与外层公钥绑定，以及尾部严格 `0x01, 0x02, ...` 填充。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库和测试均使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror`（MSVC 使用 `/W4 /WX`）构建。

## 公共接口

仅需包含：

```cpp
#include "kms/openssh_key_audit.h"
```

元数据审计（不解密私钥段）：

```cpp
kms::openssh::AuditPolicy policy;
kms::openssh::AuditReport report;
kms::openssh::AuditError error =
    kms::openssh::audit_pem(pem, policy, report);
```

调用方完成解密后接受全量审计（推荐用于准入网关）：

```cpp
kms::openssh::AuditError error = kms::openssh::audit_pem(
    pem,
    decrypted_private_section,
    kms::openssh::cipher_block_size(report.envelope.ciphername),
    policy,
    report);
```

也可以独立调用：

- `decode_openssh_pem`：严格 PEM/Base64 解码。
- `parse_openssh_key_v1`：帧、密码/KDF 策略和外层公钥审计。
- `audit_private_section`：`checkint`、公私钥绑定和填充审计。
- `strict_base64_decode`：严格 Base64 解码器。

成功时 `AuditError::code == ErrorCode::Ok`；失败时包含错误码、输入偏移和说明。全量审计成功时 `AuditReport::private_section_verified == true`。仅元数据审计时该标志保持 `false`。

## 策略

`AuditPolicy` 默认值适用于生产准入：

- `production_mode = true`
- `allow_plaintext_private = false`
- `min_bcrypt_rounds = 16`
- `max_bcrypt_rounds = 1000000`
- `min_bcrypt_salt_bytes = 16`（实现始终保留 16 字节绝对下限）
- `max_keys = 64`
- `max_pem_bytes = 64 MiB`
- `max_decoded_bytes = 48 MiB`
- `max_field_bytes = 16 MiB`

仅在明确需要审计历史明文私钥时，同时设置
`production_mode = false` 与 `allow_plaintext_private = true`。

## 安全边界

该库不实现密码解密或 `bcrypt_pbkdf`，因此加密私钥的全量公私钥绑定审计要求调用方传入解密后的私钥段。未提供明文段时，只能验证容器元数据、KDF 参数和外层公钥结构，报告会明确标记私钥段未验证。

## 测试覆盖

单元测试构造完整 SSH 线格式密钥，覆盖：

- 合法加密 `ssh-ed25519`、`ssh-rsa`、ECDSA 私钥及解密私钥段；
- 严格 Base64 非法字符、填充和保留位；
- PEM 前后夹带、重复块、缺失边界；
- `0xFFFFFFFF` 长度字段和缓冲末尾尾随字节；
- `bcrypt` 低轮次、高轮次、短盐和 KDF 尾部多余字节；
- 明文私钥生产策略阻断与显式审计模式；
- `checkint` 不一致、私钥段长度非法；
- 外层 `ssh-ed25519` 公钥与内层 `sk[32..63]` 掉包；
- 非确定性尾部填充隐蔽字节；
- 弱 RSA、非法 RSA 指数、压缩 ECDSA 点和密钥数量边界。
