# PACE-CPP

纯 C++17 实现的 PACE（Password Authenticated Connection Establishment，
ICAO 9303 / BSI TR-03110）PCD（闸机读写控制宿主）侧状态机与消息核验库，
面向 eMRTD 电子旅行证件芯片的 `General Authenticate` 四步交互。

库本身**零第三方依赖、不含任何密码算法实现**：AES-CBC、AES-CMAC、
SHA-256、随机数以及椭圆曲线点运算（ECDH 提供者）全部由调用方通过
`pace::CryptoCallbacks` 回调注入。仓库附带 CMake 工程与自包含 C++17
测试集；测试内置一套真实的参考实现（SHA-256 / AES-128/192/256 /
AES-CMAC / secp256r1），端到端驱动状态机并覆盖全部指定攻击场景。

## 协议流程与安全不变量

`7C`（Dynamic Authentication Data）按 DER 严格解析，四步交互与库内
校验如下（奇数 tag 为 PCD→PICC，偶数 tag 为 PICC→PCD）：

| 步骤 | 报文 | 库内处理与拒绝条件 |
| --- | --- | --- |
| GA#1 | `7C{80 = AES-CBC(K_pi, s)}` | 严格 DER；用 `K_pi`（零 IV、单块）解密 Nonce `s`；拒绝全零 `s`（`NonceZero`） |
| GA#2 | PCD 发 `7C{81}`，收 `7C{82}` 映射公钥 | 校验 `82` 为 `04‖X‖Y` 合法未压缩点、在曲线上、非无穷；`82 != 81`；`H = SK_PCD1·PK_PICC1`；`G' = s·G + H`；`G'` 为无穷立即中止（`MappingBaseInfinity`） |
| GA#3 | PCD 发 `7C{83}`（基于 `G'`），收 `7C{84}` | 点安全校验；**强制 `84 != 83` 防反射**（`ReflectionPublicKey`）；ECDH 共享点取 x 坐标，派生 `KS_Enc`/`KS_MAC` |
| GA#4 | PCD 发 `7C{85 = T_PCD}`，收 `7C{86 = T_PICC}` | 构造 `7F49{06 <OID> 86 <对方公钥>}` 模板；`T = AES-CMAC(KS_MAC, 模板)[0..7]`；对 `86` 做 8 字节常量时间比对；错配即 `TokenMismatch` 并清零会话态 |

状态机相位固定为
`AwaitNonce → AwaitMapPeer → AwaitEphPeer → AwaitTokenPeer → Completed`；
任一字段错配、长度错误或步骤乱序都会使会话进入 `Failed` 并 scrub 全部
秘密，后续调用返回 `SessionFailed`/`SessionCompleted`。

## OID 白名单与降级拦截

仅允许以下 `id-PACE-ECDH-GM-AES-CBC-CMAC` 套件（OID 内容按 DER 编码
精确匹配，且 `K_pi` 长度必须与套件一致）：

| 套件 | OID | 密钥长度 |
| --- | --- | --- |
| `id-PACE-ECDH-GM-AES-CBC-CMAC-128` | `0.4.0.127.0.7.2.2.4.2.2` | 16 |
| `id-PACE-ECDH-GM-AES-CBC-CMAC-192` | `0.4.0.127.0.7.2.2.4.2.3` | 24 |
| `id-PACE-ECDH-GM-AES-CBC-CMAC-256` | `0.4.0.127.0.7.2.2.4.2.4` | 32 |
| `id-PACE-ECDH-GM-3DES-CBC-CBC`（显式拒绝） | `0.4.0.127.0.7.2.2.1.3` | — |

已知 BSI 3DES 分支（`0.4.0.127.0.7.2.2.1.*`）返回
`OidDowngradeRejected`；其余非白名单 OID 返回 `OidNotWhitelisted`；
`K_pi` 长度不匹配返回 `OidKeyLengthMismatch`。令牌模板内嵌的 OID 同时
被 CMAC 绑定，篡改 OID/公钥必然导致令牌核验失败。

## 严格 DER 保证

- 拒绝不定长编码（长度首字节 `0x80` → `DerIndefiniteLength`）。
- 拒绝非最短长度（长形式首长度字节为 `0x00`、OID/base-128 前导零组 →
  `DerNonMinimalLength`/`OidMalformed`）。
- 拒绝截断、长度溢出、TLV 越界、外层 `7C` 之后的尾随脏字节
  （`DerTruncated`/`DerLengthOverflow`/`DerTrailingBytes`）。
- `7C` 内层只接受 `0x80..0x86`，每个 tag 至多出现一次
  （`AuthDataDuplicateTag`/`AuthDataUnexpectedTag`）。
- 提供独立的严格 DER 读写器（`pace::der`）与 `7F49` 模板解析。

## 目录结构

```
include/pace/pace.hpp      公共 API：错误码、DER/OID、7C/7F49、回调、PcdPace、ReplayGuard
src/util.cpp                hex、常量时间比较、安全清零、错误文案、ReplayGuard
src/der.cpp                 严格 DER TLV 解析/编码
src/oid.cpp                 OID 解码/编码、白名单与 3DES 分类
src/authdata.cpp            7C 编解码、7F49 模板、K_pi/KDF/令牌辅助函数
src/pace_session.cpp        PCD 四步状态机与全部点安全/绑定检查
tests/mini_test.hpp         极简测试框架
tests/fake_crypto.hpp/.cpp  自包含参考密码后端（SHA-256/AES/CMAC/P-256/RNG）
tests/pace_tests.cpp        17 组测试与 FakePICC 芯片侧预言机
CMakeLists.txt              pace_core 静态库 + pace_tests + CTest
```

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行 ./build/pace_tests
```

要求 C++17 编译器（AppleClang/Clang/GCC）与 CMake ≥ 3.16，无外部依赖。
只构建库可加 `-DPACE_BUILD_TESTS=OFF`。测试在
`-Wall -Wextra -Wpedantic -Wshadow -Werror` 下零警告通过，并在
AddressSanitizer + UndefinedBehaviorSanitizer 下全量通过。

> 受限 macOS 会话中 `/usr/bin/ar`、`/usr/bin/ranlib` 可能是依赖
> xcode-select 的 shim 而无法工作；`CMakeLists.txt` 会自动改用当前编译器
> 真实路径同目录下的 `ar`/`ranlib`（或 `libtool`），无需手动指定。

## 宿主集成示例

调用方先用自己的密码库（如 OpenSSL）实现 `pace::CryptoCallbacks`
（所有函数指针非空，`user` 透传上下文，回调对象在会话期间保持有效），
然后驱动状态机：

```cpp
#include "pace/pace.hpp"
using namespace pace;

CryptoCallbacks cb = make_openssl_callbacks();  // AES/CMAC/SHA256/ECDH/RNG

PcdConfig cfg;
cfg.oid_content       = oids::ecdh_gm_aes_cbc_cmac_128();  // 来自 EF.CardAccess
cfg.k_pi              = derive_kpi(cb, mrz_or_can_password, 16, err);
cfg.curve_coord_bytes = 32;                                 // P-256/brainpoolP256r1
cfg.crypto            = &cb;

PaceError err = PaceError::Ok;
PcdPace pcd(cfg, err);   // 构造即做 OID 白名单与 K_pi 长度校验
if (err != PaceError::Ok) { /* 拒绝/降级，例如 OidDowngradeRejected */ }

Bytes next = pcd.initial_command();    // 首个 GA 数据：7C 00
// 依次把芯片返回的 7C 响应喂入，并把返回的 next 作为下一条 GA 命令：
pcd.process_response(resp_7c_80, next);  // -> 7C{81}
pcd.process_response(resp_7c_82, next);  // -> 7C{83}（内部完成 GM 映射）
pcd.process_response(resp_7c_84, next);  // -> 7C{85}（派生密钥并生成 T_PCD）
pcd.process_response(resp_7c_86, next);  // -> 空；核验 T_PICC

if (pcd.completed()) {
    Bytes ks_enc = pcd.ks_enc();        // 后续安全通道加密密钥
    Bytes ks_mac = pcd.ks_mac();        // 后续安全通道 MAC 密钥
}
```

`derive_kpi` 提供 `K_pi = SHA-256(口令)[0..key_len]` 的便捷派生；MRZ/CAN
的具体编码由宿主按 ICAO 9303 处理后传入。需要重放防护时可用
`ReplayGuard` 记录 `pcd.nonce_s()`。

## 令牌模板与 KDF 说明

- `7F49` Public Key Data Object 采用 TR-03110 / ICAO 9303-11 §4.5 布局：
  `7F 49 <len> { 06 <OID DER> 86 <04‖X‖Y> }`（不含域参数）。
- 令牌为 CMAC 完整 16 字节的前 8 字节。生成某一方令牌时，模板中的公钥是
  **该方从对端收到的临时公钥**：PCD 的 `T_PCD`（tag 85）绑定 PICC 的
  `84`；PCD 核验 `T_PICC`（tag 86）时用 PCD 自己发出的 `83` 重建模板。
  这与 OpenPACE `PACE_STEP3D_compute_authentication_token(ctx, peer_pub)`
  及 jMRTD `PACEProtocol.generateAuthenticationToken` 的语义一致，两个
  方向的令牌因绑定不同公钥而不同。
- 会话密钥使用 SHA-256 计数器 KDF：
  `H_i = SHA256(ECDH_x ‖ s ‖ BE32(counter))`，拼接后切分为
  `KS_Enc ‖ KS_MAC`（各 `key_len` 字节），将映射 Nonce `s` 绑定进会话
  密钥。

## 测试覆盖

17 组测试、265 个断言，全部通过；关键场景：

- `handshake_aes128/192/256_gm_ecdh`：真实密码端到端合法四步握手，
  PCD 与 FakePICC 派生的 `KS_Enc/KS_MAC` 完全一致，双向令牌均核验通过，
  全部报文可被严格解析器重解析。
- `primitive_known_answers`：SHA-256（空/`abc`）、FIPS-197 AES-128/256
  分组向量、RFC 4493 CMAC 三组向量（含空消息）、P-256 生成元在曲/
  `n·G=∞`，以及与 LibreSSL `pkeyutl` 生成的 ECDH 向量逐字节一致。
- `oid_whitelist_and_3des_downgrade`、
  `oid_downgrade_session_rejected`：白名单/OID 字符串往返、3DES 分支识别
  与构造期拒绝、`K_pi` 长度错配、回调缺失。
- `strict_der_and_canonical_7c`：不定长/非最短长度/尾随/截断/重复 tag/
  越界 tag/错误外层 tag，以及 `7F49` 规范字节前缀。
- `zero_decrypted_nonce_rejected`：解密出全零 `s` 中止。
- `illegal_curve_point_rejected`：非曲点 `(0,0)`、错误编码、零长度无穷
  编码；失败后会话锁定且密钥清空。
- `mapped_base_infinity_aborts`：脚本化 PCD 映射私钥为 1、恶意对端发送
  `PK82 = (n-1)·G = -G` 并令 `s=1`，强制 `G' = G + (-G) = ∞`。
- `reflection_public_key_rejected`、
  `second_round_illegal_point_rejected`：`84 == 83` 反射与第二轮非法点。
- `tpicc_token_tamper_rejected`：翻转 `T_PICC` 一字节 → `TokenMismatch`；
  7 字节令牌 → `TokenLengthInvalid`；失败后 `ks_mac()` 为空。
- `step_reordering_rejected`：首步投递 `82` 报文、前进后重放 `80`、
  完成后再次输入。
- `wrong_password_fails_authentication`：PCD 使用错误口令派生的 `K_pi`，
  双向令牌核验均失败。
- `replay_guard_and_session_freshness`：Nonce 去重与两次会话密钥不同。
- `constant_time_compare_basic`。

## 范围说明

本库交付 PCD 侧 PACE 握手、报文核验与会话密钥派生；不包含 PACE 之后的
Secure Messaging 加密封装、Terminal/Chip Authentication、APDU 传输与
MRZ 校验位处理——这些由宿主应用与回调适配层负责。
