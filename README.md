# keyring_audit

`keyring_audit` 是一个零第三方依赖的 C++17 静态库，用于在准入宿主机或容器前，
对 Linux keyrings 快照、`key_perm_t` 权限和 `asymmetric` 密钥中的 X.509 信任根
做确定性安全审计。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库源码和测试均以 `-Wall -Wextra -Wconversion -Werror` 编译。公共头文件为
`include/keyring_audit.hpp`，目标名为 `keyring_audit::keyring_audit`。

## 快速使用

```cpp
#include "keyring_audit.hpp"

keyring_audit::Snapshot snapshot;
// Fill snapshot.keys and snapshot.roots from the host/container keyring dump.

keyring_audit::AuditOptions options;
options.audit_time = 1767225600;  // X.509 validity baseline, Unix seconds.

const keyring_audit::AuditResult result =
    keyring_audit::audit_snapshot(snapshot, options);
if (!result.ok()) {
    for (const auto& violation : result.violations) {
        // Reject admission and emit policy telemetry.
        report(keyring_audit::to_string(violation.code), violation.message);
    }
}
```

`audit_time == 0` 时库使用当前系统时间。审计时间只影响高危临时密钥过期检查与
X.509 `notBefore`/`notAfter` 检查。

## 审计语义

- `KeyObject::serial` 必须为正的唯一 `key_serial_t`；只有 `KeyType::Keyring`
  可以包含 `links`，每个链接目标必须存在。
- 链接图从每个 keyring 以深度 1 开始做 DFS。任意直接或间接环路均被阻断；
  `AuditOptions::max_keyring_depth` 只能收紧内核硬上限 6，链上第 7 个 keyring
  会产生 `KeyringDepthExceeded`。
- `RootKind::Session/Process/Thread/User` 是应用侧审计根。根可达的
  `user`/`logon`/`encrypted` 密钥必须与根具有完全相同的 `user_ns_id` 与
  `session_id`；否则产生 `CrossNamespaceKeyLeak`。`BuiltinTrustedKeys` 和
  `Platform` 根用于标记系统信任锚；根名称 `.builtin_trusted_keys`、
  `.secondary_trusted_keys`、`.platform` 也会被识别为系统信任锚。
- 权限按 `POS 31:24`、`USR 23:16`、`GRP 15:8`、`OTH 7:0` 解释，每段低 6 位
  有效、高 2 位必须为零。`effective_permissions()` 返回未展开的低 6 位掩码：
  先按 UID、主/附加 GID、OTH 的优先级选择身份段，再把 possessor 段按位或入
  结果，与内核 `key_task_permission()` 一致。
- 私有密钥不得通过 `KEY_OTH` 开放 READ/WRITE/LINK/SETATTR；`logon` 任意段
  均不得开放 READ；`user`/`logon`/`encrypted` 不得向 `KEY_GRP` 开放 READ 或
  SETATTR。需要公开只读能力时，调用方可显式设置 `publicly_accessible`。
- `high_risk_temporary` 密钥必须有 `expiry`，且活跃密钥在审计时间不得已过期。
- 每个 `asymmetric` 载荷都按严格 DER 解析为 X.509 v3 证书：拒绝不定长、
  非最短长度、非最短 INTEGER/OID、尾部垃圾和非法 BIT STRING。证书要求正整数
  serial、非 MD5/SHA-1 的允许签名算法、有效的 UTC/GeneralizedTime，以及
  RSA >= 2048 位或 P-256/P-384 未压缩 EC 公钥。
- 系统信任根中的证书必须具有 `BasicConstraints cA == TRUE` 和
  `KeyUsage keyCertSign`。任何 `cA == FALSE` 但置位 `keyCertSign` 的证书都会
  被拒绝；重复扩展和未知 critical 扩展同样被拒绝。

## 测试覆盖

`tests/keyring_audit_tests.cpp` 自带 DER 证书构造器，不依赖 OpenSSL，覆盖：

- 多租户/多命名空间合法隔离、合规 POS/USR、受控 `logon`/`encrypted` 密钥；
- 合法 RSA-2048 与 EC P-256/P-384 v3 CA 信任根；
- 跨 `user_ns`/跨会话敏感密钥泄漏；
- keyring 环路、7 层 keyring 链；
- `KEY_OTH` READ/SETATTR、保留位、`logon` READ；
- RSA-1024、SHA-1、`cA == FALSE` 冒充系统信任根；
- 证书已过期、尚未生效及 GeneralizedTime 有效期；
- 不定长、非最短长度和顶层尾随垃圾 DER 输入。
