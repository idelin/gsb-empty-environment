# GSB PKINIT 强证书映射核验库（C++17）

面向企业域控安全代理 / 零信任身份验证器的纯 C++17 核验库：在审批基于智能卡/证书的
Kerberos PKINIT（RFC 4556）登录请求前，直接解析原始 X.509 客户端证书扩展与目录账户
绑定元数据，强制执行 KB5014754 **Full Enforcement** 强证书映射，阻断 ADCS
ESC1/ESC9/ESC10/ESC16 类弱映射域管冒充攻击。

- **零外部依赖**：仅使用 C++17 标准库；内置严格 DER（X.690）解析器与 DER 编码器。
- **严格编译**：以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 干净通过；
  库代码另通过 `-Wsign-conversion` 与 ASan+UBSan。
- **直接吃原始证书字节**：输入 DER（CLI 另支持 PEM），无需 OpenSSL/Python。
- **失败闭合（fail-closed）**：结构畸形、扩展缺失、SID 无法解析、身份冲突、时间倒挂
  一律拒绝，并返回稳定的机器可读 `VerifyCode` 与诊断详情。

## 攻击与防线对照

| 攻击 / 策略点 | 攻击手法 | 本库拦截点 | 结果码 |
| --- | --- | --- | --- |
| ESC1（模板允许申请者指定主题/SAN） | 低权用户在 ESC1 模板中把 SAN 伪造成域管 UPN 申领证书 | 即使 SAN/UPN 完全伪造，CA 盖入的强 SID 仍是申领账号 SID，与目标域管 `objectSid` 不一致 | `SidMismatch` |
| ESC9 / `CT_FLAG_NO_SECURITY_EXTENSION` | 模板设置 `0x00080000`，CA 签发不带 `szOID_NTDS_CA_SECURITY_EXT` 的证书；攻击者把低权账号 UPN 改成域管名后申领证书 | 强制要求强 SID 扩展存在 | `StrongSidExtensionMissing` |
| ESC16（CA 禁用 SID 扩展） | CA `DisableExtensionList` 含 `1.3.6.1.4.1.311.25.2` 或未打补丁，所有证书无 SID | 同上 | `StrongSidExtensionMissing` |
| ESC10（UPN 匹配 / SID 不符） | 证书 UPN/PKINIT 名与目标域管一致，但强扩展内 `objectSid` 是申领账号（低权）的不可变 SID | 扩展 SID 与目录账号 `objectSid` 规范化后**精确相等** | `SidMismatch` |
| 普通代码签名/邮件证书用于登录 | 证书 EKU 仅 `codeSigning`/`emailProtection`，或缺少客户端认证 EKU | 强制 `Client Authentication` 与 `id-pkinit-kp-clientAuth` 双 EKU（可配置为任一登录用途） | `MissingClientAuthEku` / `MissingPkinitClientAuthEku` / `NoLoginEku` |
| 多值 `msUPN` 混淆 | SAN 中塞入多个冲突 UPN / 多个 PKINIT 主体 | 唯一身份核验 + 交叉一致性 | `MultipleUpnConflict` / `MultiplePkinitPrincipalConflict` / `UpnPkinitMismatch` |
| 可变名弱匹配 | 仅靠 UPN / `sAMAccountName` / `dNSName` 映射 | SID 为权威锚点；UPN/PKINIT/DNS 只做一致性辅助，DNS 永不参与映射 | `SidMismatch` / `UpnAccountMismatch` |
| 账号重建/历史复用 | 账号删除重建后 SID/创建时间变化，旧证书仍被继承 | `notBefore` 不得早于目录 `whenCreated` | `CertIssuedBeforeAccountCreated` |
| 畸形/伪造 SID 扩展 | 扩展存在但内层无法解析或含多个冲突 SID | 严格解码 + 规范化 + 冲突检测 | `StrongSidExtensionMalformed` / `MultipleStrongSidsConflict` |

## 目录结构

```
include/gsb/pkinit/
  der.hpp        严格 DER 读取器/写入器、ByteView、时间解析
  oid.hpp        OID 解码/编码与全部微软/PKINIT 常量
  sid.hpp        Windows SID 二进制 <-> SDDL 字符串规范化
  certificate.hpp X.509 证书模型与 parseCertificate()
  policy.hpp     DirectoryAccount / PolicyOptions / VerifyResult / verify*()
src/             上述模块实现
tests/           自研轻量测试框架 + DER 证书夹具构建器 + 41 个用例
tools/
  pkinit_inspect.cpp   证书解析 + 策略裁决 CLI（支持 DER/PEM 与 --expect-code）
  gen_samples.cpp      生成五个攻击/放行场景的样例夹具
scripts/compile_strict.sh  不依赖 CMake 的严格 flags 直接编译+测试
CMakeLists.txt   静态库 gsb_pkinit + pkinit_tests + CLI + ctest 集成
```

## 构建与测试

### CMake（推荐）

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cd build && ctest --output-on-failure
```

CTest 共 9 项：41 个单元断言用例（`unit_tests`）、样例生成，以及 7 个 CLI 端到端
断言（合规 DER/PEM 放行；ESC9/ESC10/缺 ClientAuth/多 UPN/纯代码签名分别返回期望码）。

### 直接使用题目指定编译命令

```bash
./scripts/compile_strict.sh
# 等价于：
# clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude -Itests \
#   src/*.cpp tests/*.cpp -o build-direct/pkinit_tests && ./build-direct/pkinit_tests
```

### 命令行核验

账户元数据文件 `account.txt`（由网关从 LDAP 解析后落盘/传入）：

```ini
object_sid=S-1-5-21-1111111111-2222222222-3333333333-500
upn=administrator@corp.example
sam_account_name=administrator
created_epoch=1577836800
label=CORP\administrator
```

```bash
./build/pkinit_inspect cert.der account.txt                 # 打印扩展摘要与裁决
./build/pkinit_inspect cert.pem account.txt               # 也接受 PEM
./build/pkinit_inspect cert.der account.txt --expect-code SidMismatch
# 退出码：0=放行或 --expect-code 命中；1=拒绝/期望码不符；2=用法/IO/解析错误
```

生成演示夹具：`./build/pkinit_gen_samples /tmp-or-workdir/samples`
（输出 `sample_ok.der/.pem`、`sample_esc9_no_sid.der`、`sample_esc10_sid_mismatch.der`、
`sample_no_clientauth_eku.der`、`sample_multi_upn.der`、`sample_codesigning_only.der`）。

## 库 API 用法

```cpp
#include "gsb/pkinit/policy.hpp"

using namespace gsb::pkinit;

DirectoryAccount account;                 // 来自目录（LDAP）的权威绑定元数据
account.object_sid = "S-1-5-21-...-500"; // 不可变 objectSid（SDDL）
account.upn       = "administrator@corp.example";
account.has_created_time = true;
account.created_epoch = 1577836800;      // AD whenCreated

PolicyOptions options;                    // 默认即 KB5014754 Full Enforcement 严格姿态
// options.eku_mode = EkuMode::RequireBoth;            // 默认：两个 EKU 都必须存在
// options.eku_mode = EkuMode::RequireAnyLoginPurpose;  // 兼容仅 ClientAuth+SmartCardLogon 模板

VerifyResult result = verifyDerCertificate(derBytes, account, options);
if (!result.allowed) {
    // result.code_name 例如 "SidMismatch" / "StrongSidExtensionMissing"
    // result.detail 为可安全记日志的中英文诊断（含期望/实际 SID）
    auditDeny(result.code_name, result.detail);
    rejectPkinit();
}
```

需要先查看/复用解析结果时：

```cpp
CertificateInfo cert = parseCertificate(derBytes);      // 抛 der::DerError 表示 DER 非法
for (const auto& upn : cert.ms_upns) { /* ... */ }
for (const auto& sid : cert.strong_sids) { /* sid.canonical 已规范化 */ }
VerifyResult r = verifyPkinitCertificate(cert, account, options);
```

## 解析的 OID 与编码事实

| OID | 名称 | 解码内容 |
| --- | --- | --- |
| `2.5.29.37` | `id-ce-extKeyUsage` | `SEQUENCE OF OID`，逐个识别密钥用途 |
| `2.5.29.17` | `id-ce-subjectAltName` | `SEQUENCE OF GeneralName`，遍历 `otherName [0]` |
| `1.3.6.1.4.1.311.20.2.3` | `msUPN`（`szOID_NT_PRINCIPAL_NAME`） | `OtherName.type-id`；`value [0] EXPLICIT` 内为 `UTF8String` 的 UPN |
| `1.3.6.1.5.2.2` | `id-pkinit-san` | `OtherName` 值为 RFC 4120 `PrincipalName`（`name-type [0] IMPLICIT INTEGER` + `name-string [1] IMPLICIT SEQUENCE OF KerberosString`），并兼容带 realm 的 `KRB5PrincipalName` 及 EXPLICIT 标签变体 |
| `1.3.6.1.4.1.311.25.2` | `szOID_NTDS_CA_SECURITY_EXT` | KB5014754 强映射扩展，内嵌目录 `objectSid` |
| `1.3.6.1.4.1.311.25.2.1` | `szOID_NTDS_OBJECTSID` | 请求侧 OtherName SID OID（解析器同样识别其嵌套形态） |
| `1.3.6.1.5.5.7.3.2` | `id-kp-clientAuth` | TLS/SSL Client Authentication |
| `1.3.6.1.5.2.3` / `1.3.6.1.5.2.3.4` | `id-pkinit-kp-clientAuth` / MS-PKCA `id-pkinit-KPClientAuth` | 均识别为 PKINIT 客户端 EKU（微软实际签发值为 `.2.3.4`） |
| `1.3.6.1.4.1.311.20.2.2` | `szOID_KP_SMARTCARD_LOGON` | 智能卡登录 EKU（`RequireAnyLoginPurpose` 模式接受） |
| `1.3.6.1.5.5.7.3.3` / `.3.4` | Code Signing / Email Protection | 明确不属于登录用途 |

`szOID_NTDS_CA_SECURITY_EXT` 的 SID 提取对真实世界多种 DER 形态做了结构化+递归识别：
微软 CA 实际签发的 `SEQUENCE { OCTET STRING(<Windows SID 二进制>) }`（主夹具即此形态，
已知向量 `01 05 00 00 00 00 00 05 15 00 00 00 ... f4 01 00 00` →
`S-1-5-21-1-2-3-500`）、裸 `OCTET STRING(SID)`、`OCTET STRING/UTF8` 内的 SDDL 字符串，
以及 `OtherName`+`1.3.6.1.4.1.311.25.2.1` 嵌套包装（二进制或字符串 SID）。
Windows SID 二进制按 [MS-DTYP] 2.4.2 严格校验（revision=1、SubAuthorityCount、
长度 `8+4*count`、小端 DWORD），再规范化为 `S-1-...` 与目录 `objectSid` 比较；
账号侧 SID 同时接受 SDDL 字符串与（未来扩展的）二进制输入。

## 单元测试覆盖（41 例，全部通过）

五个要求的必测场景位于 `tests/test_policy.cpp`：

- `policy_compliant_strong_sid_pkinit_allows`：双 EKU + msUPN/id-pkinit-san 一致 +
  强 SID 与域管 `objectSid` 精确一致 + 签发晚于账号创建 → `Ok` 放行。
- `policy_esc9_missing_strong_sid_extension_blocked`：无 SID 扩展（模拟
  `CT_FLAG_NO_SECURITY_EXTENSION`）→ `StrongSidExtensionMissing`。
- `policy_esc10_upn_matches_but_sid_mismatch_blocked`：UPN/PKINIT 均为
  `administrator@corp.example`，扩展 SID 为低权账号 `-1107`，目标账号为域管 `-500`
  → `SidMismatch`，诊断同时打印两个 SID。
- `policy_missing_client_auth_eku_rejected`：仅含 PKINIT EKU、缺
  `1.3.6.1.5.5.7.3.2` → `MissingClientAuthEku`；另含纯代码签名/纯邮件 EKU 用例。
- `policy_multiple_msupn_confusion_blocked`：同一证书两个冲突 msUPN
  （`administrator@...` 与 `root@...`）→ `MultipleUpnConflict`。

其余覆盖：严格 DER（ indefinite/非最小长度/越界/尾随字节/整数补码/时间）、
OID 编解码与非法向量、SID 已知向量与畸形拒绝、五种 SID 扩展编码互通、
PKINIT 三种标签形态、截断/垃圾证书、畸形 SID 扩展 fail-closed、双 SID 冲突、
PKINIT 多值/UPN-PKINIT 不一致/账号 UPN 绑定、签发早于账号创建、
`RequireAnyLoginPurpose` 兼容模式、`verifyDerCertificate` 入口、低权账号正向放行，
以及用系统 LibreSSL 独立编码证书的交叉解析验证。

## 集成边界与部署建议

- 本库是**身份绑定/映射策略核心**：解析与策略判定不做密码学签名链、证书有效期
  链验证、CRL/OCSP 与 NTAuth 校验——这些应由认证网关在调用本库前后完成
  （网关仍需验证证书由受信企业 CA 签发且未吊销）。
- 目录元数据必须在登录时从权威 LDAP 读取（`objectSid` 单值且不可变；
  `whenCreated` 用于时间核验）；不要信任请求方自带的账号属性。
- 默认 `EkuMode::RequireBoth` 对应题目最严格口径；若现网智能卡模板只签发
  `ClientAuth + SmartCardLogon`（MS-PKCA 允许 PKINIT EKU **或** ClientAuth），
  可切换 `RequireAnyLoginPurpose`，SID 强映射门禁不受影响。
- 时间窗校验默认关闭（由网关传入可信时钟 `now_epoch` 开启）；账号创建时间核验默认开启。
- 所有解析在有界缓冲区上进行，递归深度受 DER 结构与输入长度约束，适合网关长期运行。
