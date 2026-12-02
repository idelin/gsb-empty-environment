# DLMS/COSEM HLS-GMAC（Mechanism 5）C++17 认证核验库

面向能源计量安全宿主（智能电网主站 / 网关 / 电表侧）的**零第三方依赖** C++17
离线核验库，处理 DLMS/COSEM（IEC 62056）关联建立（AARQ/AARE）与全局保护
APDU（`glo_*`）事务，覆盖 HLS-GMAC 四步双向认证、Security Header 精确解析、
AES-GCM/GMAC 标签回调校验、32 位 Invocation Counter 单调持久化、安全降级拦截
与“认证未完成禁止放行 OBIS 写/动作”状态闸门。

库本身**不内嵌任何密码算法**：AES-128/192/256-GCM（含 GMAC）由调用方通过
`dlms::GcmOpenCallback` 注入（可包装 OpenSSL、平台 Crypto 或硬件安全模块）。
全部代码仅使用 C++17 标准库；单元测试自带一个经 NIST SP 800-38D 向量验证的
极简 AES-128-GCM 后端作为回调实现与报文构造器。

## 威胁模型与核验要点

任务描述的攻击链：认证模块若（1）不校验加密上下文 OID 而接受无加密 AARQ、
（2）接受 <8 字节弱挑战、（3）允许明文策略回退、（4）未核验 Pass 3/Pass 4
双向标签即进入数据访问态、或（5）不持久化校验 IC 单调递增，攻击者即可重放
历史 `glo_actionRequest`（`0xCB`）远程操控电表断合闸（Disconnect Control，
Class 70 / OBIS `0.0.96.3.10.255` / method 1）。

本库对上述每一环给出确定性拒绝（`dlms::ErrorCode`），并由 20 个单元测试、
285 条断言覆盖。

## 目录结构

```
include/dlms/
  common.hpp       Bytes/ByteView、大端读写、hex、协议长度常量
  error.hpp        ErrorCode、ErrorInfo、Result<T>/Status、DlmsException
  ber.hpp          严格 BER 读器（规范长度）与 OID 编解码
  constants.hpp    APDU tag、OID、SC 位掩码、Association/Disconnect OBIS
  aarq.hpp         AARQ(0x60)/AARE(0x61) 解析与上下文/机制分类、挑战/标题校验
  security.hpp     SecurityControl、GloFrame、IV/AAD 构造、HLS token、A-XDR Action 解析
  crypto.hpp       GcmRequest 与 GcmOpenCallback 注入契约
  ic_tracker.hpp   IcScope / IcTracker / IcPersistence / MemoryIcStore / FileIcStore
  session.hpp      HlsGmacSession 四步状态机与授权闸门
  dlms.hpp           umbrella 头
src/               对应实现（编译为静态库 dlms_hls）
tests/
  test_dlms_hls.cpp   20 个测试用例 + 极简测试框架 + main
  aes_gcm128.hpp      测试专用 AES-128-GCM/GMAC（NIST 向量校验通过）
  wire_builder.hpp    测试专用 DLMS 报文构造器（AARQ/AARE/glo/Action/token）
CMakeLists.txt     静态库 + dlms_tests + ctest
```

## 构建与测试

要求 C++17 编译器与 CMake ≥ 3.16（无外部依赖、无网络）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行测试二进制
./build/dlms_tests
```

预期输出：`20 tests`、`285 assertion checks, 0 failures`，ctest
`100% tests passed`。

> 沙箱提示：在部分 macOS 最小镜像中 `/usr/bin/ar`、`/usr/bin/ranlib` 是
> xcode-select 垫片，会在无活动开发者目录时报错。`CMakeLists.txt` 会在存在
> `/Library/Developer/CommandLineTools/usr/bin/ar` 时自动改用真实 CLT 归档器；
> 也可手动 `-DCMAKE_AR=... -DCMAKE_RANLIB=...`。

仅编译库做语法/告警检查（已验证 `-Wall -Wextra -Wpedantic -Wconversion
-Wshadow -Werror` 干净）：

```bash
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror \
  -Iinclude -c src/session.cpp -o session.o
```

## 线格式与判定规则

### ASN.1 BER / A-XDR 解码

- 外层 AARQ=`0x60`、AARE=`0x61`；每个 TLV 均经严格 BER 读取。
- **长度规范性**：拒绝不定长（`0x80`）、长形式首字节前导零、长度 <128 却使用
  长形式（如 `81 05`）、长度越界与截断。
- 上下文字段按 ACSE tag 号分派，并同时兼容 IMPLICIT 原始值与 EXPLICIT 包装
  （`A1 .. 06 .. OID`、`A4 .. 04 08 <title>` 等真实编码器风格）。
- Application Context Name 必须为
  `LN_referencing_with_ciphering = 2.16.756.5.8.1.2`
  （BER 内容 `60 85 74 05 08 01 02`，TLV `06 07 60 85 74 05 08 01 02`）。
  遇到 `...8.1.1`（LN 无加密）等明文上下文返回
  `PlaintextContextDowngrade`；SN 上下文/未知 OID 返回 `BadApplicationContext`。
- Mechanism Name 必须为 HLS-GMAC authentication-mechanism 5
  `2.16.756.5.8.2.5`（TLV `06 07 60 85 74 05 08 02 05`）；兼容历史别名
  `2.16.756.5.8.2.4`；其余返回 `UnsupportedMechanism`。
- System Title：AARQ 的 calling `[4]`（客户端）与 called `[8]`（服务端）、
  AARE 的 responding `[4]`（服务端）均必须恰好 8 字节，否则
  `BadSystemTitleLength`；AARE 响应标题必须与 AARQ called 标题一致
  （`TitleMismatch`）。
- 双向挑战：`CtoS` 位于 AARQ calling-authentication-value `[3]`，`StoC`
  位于 AARE responding-authentication-value `[10]`；长度必须在 **8..64**
  字节，短于 8 返回 `WeakChallenge`，长于 64 返回 `ChallengeTooLong`；
  `CtoS == StoC` 返回 `EqualChallenges`（规范要求中止关联）。
- AARE `result [2]` 必须为 `0`（accepted），否则 `BadAssociationResult`。

### 全局保护帧（glo）

支持标签：`glo_initiateRequest 0x21` / `0x28`、`glo_readRequest 0x25` /
`0x2C`、`glo_writeRequest 0x66` / `0x67`、`glo_actionRequest 0xCB`、
`glo_actionResponse 0xCF`（标签字节原样保留，解析器不依赖穷举白名单）。

帧布局（外层 `tag || BER-length` 之后）：

```
SC(1) | IC(4, 大端) | 载荷密文(N) | GMAC/GCM Tag(12)
```

Security Control 字节位布局（Green Book Table 45，与 Gurux/gosem 一致）：

| 位 | 含义 |
|---|---|
| 0..3 | Security Suite 编号（0=Suite 0 AES-128-GCM，1/2=Suite 1/2） |
| 4 (`0x10`) | Authentication 位 |
| 5 (`0x20`) | Encryption 位 |
| 6 (`0x40`) | Key set（0 单播 / 1 广播） |
| 7 (`0x80`) | Compression |

Suite > 2 返回 `UnsupportedSecuritySuite`；SC suite 与会话配置不一致返回
`BadSecurityControl`。策略默认要求“认证 + 加密”：仅置认证位（如 `0x10`）
而无加密位（`0x20`）返回 `SecurityDowngrade`，且该检查先于 IC 与密码校验。

密码学派生（与任务规定一致）：

```
IV  = SenderSystemTitle[8] || IC[4 大端]          # 恰 12 字节
AAD = SC[1] || AK                                 # 帧载荷校验
```

回调收到 `GcmRequest{key=EK(缺省回退 AK), iv, aad, ciphertext=载荷, tag=末12字节}`，
必须校验标签并解密出内层 APDU；失败返回 `CryptoVerifyFailed`。

### 四步 HLS-GMAC 双向认证

状态机 `dlms::HlsGmacSession`：

```
Created
  -- ingest_aarq(0x60, Pass 1: CtoS) ----------> AarqValidated
  -- ingest_aare(0x61, Pass 2: StoC) ----------> AareValidated
  -- ingest_pass3(0xCB, f(StoC) 令牌) ---------> Pass3Verified（客户端已认证）
  -- ingest_pass4(0xCF, f(CtoS) 令牌) ----------> Authenticated（双向认证完成）
```

Pass 3 是发往 Association LN 对象（ClassId=15，OBIS `0.0.40.0.0.255`，
method `reply_to_HLS_authentication`=1）的 `glo_actionRequest`；Pass 4 是对应
`glo_actionResponse`。内层 ACTION APDU 经回调解密后按 A-XDR 位置字段解析
（invoke(1) / class-id(2 BE) / instance-id(6 OBIS) / method-id(1) / Data）。

Pass 3/4 的响应值为任务规定的 **17 字节令牌**：

```
Token = SC(1) || IC(4, BE) || T(12)
T     = AES-GMAC(AK, IV = SenderTitle || IC,
                AAD = SC || AK || <对端挑战>)
```

其中 Pass 3 绑定 `StoC`（客户端证明），Pass 4 绑定 `CtoS`（服务端证明）。
库先校验令牌内嵌 `SC/IC` 与外层 Security Header 完全绑定
（`TokenBindingMismatch`），再以空密文调用同一 AES-GCM 回调做 GMAC 标签核验；
伪造/错误标签返回 `ChallengeTagMismatch`。

### Invocation Counter 单调与持久化

- 安全上下文键为 `(ClientTitle, ServerTitle, Suite)`；每个方向（C→S 使用
  客户端标题、S→C 使用服务端标题作为 IV 发送方）各自维护 32 位高水位。
- 规则：`IC == 0xFFFFFFFF` 直接 `IcSaturation`（饱和哨兵，禁止回绕）；
  等于高水位 `IcDuplicate`（重放）；小于高水位 `IcRollback`（倒退）；
  大于才通过。
- 采用 **check → 全部核验成功 → commit** 两阶段：密码/标签失败不消耗 IC。
- `IcPersistence` 接口可注入；内置 `MemoryIcStore` 与零依赖文本文件
  `FileIcStore`（每行 `<scope-key> <ic>`，每次推进落盘）。重启后新
  `HlsGmacSession` 复用同一 `FileIcStore` 即可识别历史帧重放/回滚
  （测试 `test_persistent_ic_survives_restart_and_blocks_history_replay`
  完整演示“重启后旧断合闸帧 IC=5 被 `IcRollback` 拦截、最新帧重放被
  `IcDuplicate` 拦截”）。

### 授权闸门

`authorize_client_request(frame)` 在非 `Authenticated` 阶段一律返回
`AuthIncomplete`——即使帧密码学完全有效。认证完成后仍依次执行：标签解析 →
SC/套件/策略降级检查 → IC 单调检查 → AES-GCM 回调校验 → 内层 ACTION 解析 →
IC 提交，成功返回 `AuthorizedClientRequest{class_id, obis, method_id, ...}`，
由宿主决定 OBIS/方法白名单（断合闸等）。

## 快速使用

```cpp
#include "dlms/dlms.hpp"

// 1) 宿主把真实 AES-GCM 实现（OpenSSL EVP / mbedTLS / 自研 / HSM）包成回调：
dlms::GcmOpenCallback gcm_open =
    [](const dlms::GcmRequest& req, dlms::Bytes& plaintext) -> bool {
        // 用 req.key / req.iv(12) / req.aad / req.ciphertext / req.tag(12)
        // 做 AES-GCM 解密并校验标签；成功填充 plaintext 并返回 true。
        // 空 ciphertext 即 GMAC（Pass3/Pass4 挑战标签）。
        return MyAesGcm::open(req, plaintext);
    };

dlms::SessionConfig cfg;
cfg.client_title = client_title8;   // 也可留空，从 AARQ 学习并交叉校验
cfg.server_title = server_title8;
cfg.suite = 0;
cfg.authentication_key = ak16;
cfg.encryption_key     = ek16;       // 留空则帧校验回退使用 AK
cfg.gcm_open = gcm_open;
cfg.persistence = &file_ic_store;   // 可选；nullptr 用内存存储

dlms::HlsGmacSession session(cfg);

if (auto st = session.ingest_aarq(aarq_bytes); !st) { /* st.error() */ }
if (auto st = session.ingest_aare(aare_bytes); !st) { ... }
if (auto st = session.ingest_pass3(pass3_frame); !st) { ... }  // 0xCB
if (auto st = session.ingest_pass4(pass4_frame); !st) { ... }  // 0xCF

// 认证完成前，任何断合闸帧都会得到 AuthIncomplete。
auto decision = session.authorize_client_request(breaker_glo_action_frame);
if (!decision) {
    // AuthIncomplete / SecurityDowngrade / IcDuplicate / IcRollback /
    // IcSaturation / CryptoVerifyFailed / ChallengeTagMismatch ...
    log(decision.error().code, decision.error().message);
    reject_frame();
} else {
    // decision.value().obis == 0.0.96.3.10.255, method == 1 (断开)
    execute_breaker_command(decision.value());
}
```

所有解析/核验入口返回 `dlms::Result<T>` / `dlms::Status`，错误码见
`include/dlms/error.hpp`（`dlms::error_code_name`）。需要异常风格可捕获
`dlms::DlmsException`（库内部主路径不抛异常跨边界）。

## 测试覆盖矩阵

| 测试用例 | 覆盖的任务要求 |
|---|---|
| `test_hex_and_big_endian` | 基础编解码 |
| `test_known_oid_constants_encoding` | 上下文/机制 OID 规范字节 |
| `test_strict_ber_rejects_noncanonical_lengths` | 非规范 BER 长度/不定长/截断阻断 |
| `test_aarq_aare_parse_explicit_and_implicit` | AARQ/AARE 解码与两种标签风格 |
| `test_plaintext_context_downgrade_rejected` | 明文上下文降级（AARQ 与 AARE） |
| `test_wrong_mechanism_rejected` | 非 Mechanism 5 拒绝 |
| `test_challenge_length_boundaries` | 7/65 弱/超长挑战拒绝，8/64 边界通过 |
| `test_bad_system_title_length` | 非 8 字节/缺失 System Title |
| `test_title_binding_and_equal_challenges` | 标题绑定、CtoS==StoC 拒绝 |
| `test_glo_frame_parse_iv_aad` | Security Header/IC/Tag 解析、IV=ST‖IC、AAD=SC‖AK |
| `test_aes_gcm_backend_nist_vectors` | 测试密码后端符合 NIST SP 800-38D |
| `test_full_four_pass_hls_gmac_mutual_authentication` | **完整四步双向认证 + 认证后断/合闸放行** |
| `test_forged_stoc_tag_rejected` | **伪造 f(StoC) 标签**、token 绑定篡改、外层密文篡改 |
| `test_unauthenticated_action_obis_blocked` | **未认证（含仅 Pass3）提前操作 OBIS 阻断** |
| `test_ic_replay_rollback_and_saturation` | **IC 重复/回滚/0xFFFFFFFF 饱和**、双向独立 |
| `test_security_downgrade_auth_only_blocked` | **加密+认证策略下仅认证位降级拦截** |
| `test_missing_crypto_callback_rejected` | 未注入回调的安全失败 |
| `test_persistent_ic_survives_restart_and_blocks_history_replay` | **IC 持久化跨重启**与历史帧重放拦截 |
| `test_suite_selector_is_part_of_ic_context` | Suite 0/1 SC 套件位与 IC 上下文隔离 |
| `test_malformed_and_random_inputs_never_crash` | 120 组随机/截断/边界畸形输入健壮性 + ASan/UBSan 干净 |

## 设计边界

- 本库是**核验/策略库**：离线解析与判定，不负责传输层（HDLC/TCP）、密钥协商
  （Suite 1/2 的 ECDH/ECDSA/证书）或 COSEM 数据模型执行。
- 密码运算全部经回调注入；测试后端仅用于测试，不构成库的依赖。
- `f(StoC)`/`f(CtoS)` 的令牌化构造按任务书规定实现为 17 字节
  `SC‖IC‖T`，GMAC 的 AAD 为 `SC‖AK‖挑战`、IV 为 `SenderTitle‖IC`；
  宿主若对接特定厂商/规范 Table 51 的逐字节变体，可在回调层与
  `HlsGmacSession` 的令牌核验处按集成规格适配（低层 `parse_*` 原语可独立复用）。
- 线程安全：`HlsGmacSession`/`IcTracker` 实例非线程安全；多连接应每连接
  一个会话，共享 `IcPersistence` 实现需自行加锁（`FileIcStore` 面向单进程
  顺序写入）。
