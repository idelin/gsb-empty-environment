# UEFI 认证变量离线核验库

这是一个零外部依赖的 C++17 库，用于在固件或变量守护进程受理
`SetVariable(EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS)` 前，
对 `PK`、`KEK`、`db`、`dbx` 的原始小端载荷执行严格解析、签名输入构造和策略校验。

库本身不实现密码学算法。调用方通过 `VerifyCallback` 注入 PKCS#7 验签实现；
库负责：

- 解析并规范化 `EFI_VARIABLE_AUTHENTICATION_2`、`EFI_TIME` 和
  `WIN_CERTIFICATE_UEFI_GUID`。
- 对 `CertData` 执行严格 DER/PKCS#7 结构校验，不接受 BER 不定长编码、
  非最小长度编码、`encapContentInfo` 内嵌内容或尾部垃圾字节。
- 精确构造 UEFI 待签原文：
  `VariableName(UTF-16LE, 无 NUL) || VendorGuid || Attributes || TimeStamp || NewData`。
- 解析 `EFI_SIGNATURE_LIST`，校验签名类型、长度关系和尾随字节。
- 按 `PK -> KEK -> db/dbx` 层级检查已验证签名者的信任归属。
- 实施严格递增时间戳、追加写去重合并和 `dbx` 吊销项保留策略。

## 文件

- `include/uefi/auth.hpp`：公共 API。
- `src/auth.cpp`：解析器、策略和状态机实现。
- `tests/auth_tests.cpp`：零依赖单元测试。

## 回调契约

`VerifyCallback` 必须完成真正的 PKCS#7 签名验证，使用
`SignatureVerificationRequest::signed_data` 作为待签原文，并使用
`pkcs7` 中的结构化为辅助信息。成功时必须：

1. 设置 `SignatureVerification::valid = true`。
2. 在 `verified_signers` 中返回实际通过验签的签名者，以及其**已通过验证的
   证书链**中可能被当前信任库直接锚定的证书身份。不得返回不参与该验证链的证书。
3. 为每个身份至少提供一个可用于信任库匹配的标识：
   - `certificate_der`：完整 DER 证书，用于匹配 `EFI_CERT_X509_GUID`。
   - `certificate_sha256`：DER 证书的 SHA-256，用于匹配
     `EFI_CERT_SHA256_GUID`。
   - `tbs_certificate_sha256`：证书 TBS 部分的 SHA-256，用于匹配
     `EFI_CERT_X509_SHA256_GUID`。

回调同步执行，`request` 内的 `ByteView` 只在本次回调执行期间有效。

## 权限与状态

`VariableStore::apply` 的内置权限矩阵：

| 目标变量 | 当前允许的签名者来源 |
| --- | --- |
| `PK` | 当前 `PK`；若 `PK` 为空且显式开启初始登记，则允许初始登记 |
| `KEK` | 当前 `PK`、`KEK` |
| `db` | 当前 `PK`、`KEK`、`db` |
| `dbx` | 当前 `PK`、`KEK`、`db` |

追加写（`EFI_VARIABLE_APPEND_WRITE`）要求：

- 新时间戳严格大于当前变量时间戳，不能只靠 `Nanosecond` 或时区字段绕过比较。
- `NewData` 必须是非空、完整的 `EFI_SIGNATURE_LIST` 序列。
- 旧条目全部保留，新条目按 `SignatureType + 条目原始字节` 去重。
- 旧 X.509 条目长度不同时会保留为多个合法签名列表，不会破坏
  `SignatureSize` 一致性。

`EFI_TIME` 在认证载荷中必须满足：年份 `1900..9999`、合法公历日期和闰年规则、
时分秒范围正确、`Pad1=0`、`Nanosecond=0`、`TimeZone=0`、`Daylight=0`、`Pad2=0`。

## 基本用法

```cpp
#include "uefi/auth.hpp"

uefi::auth::VariableStore store;

// 从平台持久化状态恢复当前 PK/KEK/db/dbx。
store.seed(uefi::auth::VariableRole::Pk, stored_pk_time, stored_pk_data);
store.seed(uefi::auth::VariableRole::Kek, stored_kek_time, stored_kek_data);

auto outcome = store.apply(
    uefi::auth::variable_name_utf16le(uefi::auth::VariableRole::Db),
    uefi::auth::kImageSecurityDatabaseGuid,
    attributes,
    raw_authentication_2_payload,
    [&](const uefi::auth::SignatureVerificationRequest& request) {
        return my_pkcs7_verifier(request.signed_data, request.pkcs7);
    });

if (!outcome.ok()) {
    // outcome.status.code 提供稳定的错误分类，message 用于日志。
}
```

`seed` 和 `clear` 是供平台启动恢复/运维路径使用的受信接口，不接受外部载荷。
生产环境中的变量更新应统一经过 `apply`。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

库和测试均启用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

测试覆盖正常替换、追加去重、X.509 变长条目合并、非法闰年、非零时区、
时间戳回滚、BER 不定长、DER 尾随垃圾、KEK 越权修改 PK、`dbx` 截断攻击、
三类签名列表类型及初始 PK 登记策略。
