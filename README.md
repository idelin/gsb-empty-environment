# CBKE-P256 — 零依赖 C++17 Zigbee Smart Energy CBKE 认证校验库

面向智能电网计量协调器安全入网宿主的嵌入式库：原生实现 NIST P-256 曲线运算、
SHA-256 / HMAC-SHA-256、大端二进制 ECQV（Certicom SEC 4）隐式证书解析与
公钥重建，并完整建模 Zigbee Smart Energy CBKE 四步双向握手
（Initiate Key Establishment → Ephemeral Data → Confirm Key Data MacU/MacV），
包含 ECMQV 共享秘密、HKDF-SHA-256 密钥派生与常量时间密钥确认校验，
以及对不可信签发者、吊销证书、非法点、反射攻击、EUI-64 篡改/未知密钥共享、
状态跳转提前导出密钥等攻击的拦截。

库本身只使用 C++17 标准库与平台 CSPRNG（macOS `arc4random_buf`、
Linux `getrandom`/`/dev/urandom`），不链接任何第三方密码库；测试与示例
同样零外部依赖。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

或直接运行便捷脚本：

```bash
./build.sh
```

产物：

- `libcbke.a`：供宿主链接的静态库，公共头在 `include/cbke/`（伞头 `cbke/cbke.hpp`）。
- `cbke_tests`：266 项断言的单元测试（`tests/test_cbke.cpp`，自带微型测试框架）。
- `cbke_demo`：两台电表完成一次完整握手并打印 `MacKey` / `KeyData` 的示例。

仅用编译器手动构建测试：

```bash
clang++ -std=c++17 -O2 -Iinclude tests/test_cbke.cpp \
  src/common.cpp src/sha256.cpp src/hmac_sha256.cpp src/rng.cpp \
  src/p256.cpp src/ecqv.cpp src/ecmqv.cpp src/session.cpp \
  -o cbke_tests && ./cbke_tests
```

## 目录结构

```
include/cbke/
  common.hpp        字节序、Hex、常量时间比较、Result<T>、Error 码
  sha256.hpp        FIPS 180-4 SHA-256（流式）
  hmac_sha256.hpp   RFC 2104 HMAC-SHA-256 与常量时间校验
  rng.hpp           平台 CSPRNG
  p256.hpp          P-256 点压缩/还原、雅可比标量乘、模 n 标量运算
  ecqv.hpp           ECQV 证书格式、解析/编码、信任锚、吊销列表、重建
  ecmqv.hpp          ECMQV、HKDF 派生、方向化确认 MAC、转录编码
  session.hpp        四步状态机 CbkeEndpoint、报文编解码、run_handshake
src/                上述模块实现（Montgomery 256 位域运算 + 雅可比公式）
tests/test_cbke.cpp 全部单元/攻击回归测试
examples/handshake_demo.cpp  宿主调用示例
tools/reference_vectors.js   独立 Node BigInt 参考向量生成器（仅开发交叉核对）
```

## ECQV 二进制证书格式（大端）

固定头 72 字节，扩展区为 TLV 序列 `u8 tag | u16 length(BE) | value`：

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 1 | 格式版本 `0x01` |
| 1 | 1 | 证书类型 `0x00`（ECQV 隐式证书） |
| 2 | 1 | 曲线标识 `0x0D`（NIST P-256，CBKE Suite 2） |
| 3 | 1 | 哈希标识 `0x02`（SHA-256） |
| 4 | 8 | 证书序列号 |
| 12 | 8 | 签发者 EUI-64（CA） |
| 20 | 8 | 主体 EUI-64（设备） |
| 28 | 4 | 生效时间（Unix 秒） |
| 32 | 4 | 有效期时长（秒，`0` 表示不强制） |
| 36 | 1 | 密钥用法标志（`0x01` = CBKE） |
| 37 | 33 | 压缩重建公钥 `P_U`（`0x02/0x03 + X`） |
| 70 | 2 | 扩展属性长度 `L`（大端） |
| 72 | L | 扩展 TLV（tag `0x01` Profile 属性、`0x02` CBKE Suite、`0x03` 设备能力） |

解析严格做边界检查、长度自洽检查与 TLV 完整性检查；`P_U` 经
`y² = x³ − 3x + b (mod p)` 与 `p ≡ 3 (mod 4)` 的平方根还原并按前缀选择奇偶，
坐标越界返回 `PointOutOfRange`，不在曲线上返回 `PointNotOnCurve`。

### 公钥重建

```
e   = SHA-256(证书完整二进制)            // 解释为标量并模 n
Q_U = e · P_U + Q_CA                    // 本库按任务规约实现的重建式
```

重建结果必须是非无穷远点且满足曲线方程，否则返回 `ReconstructionFailed`。
签发侧辅助函数 `ecqv::issue_certificate` 给定 CA 私钥 `d_CA` 与重建随机数
`k`（`P_U = k·G`），导出与 `Q_U` 匹配的主体私钥份额
`d_U = e·k + d_CA (mod n)`，保证 `d_U·G = Q_U`；`CbkeEndpoint::create`
会再次校验宿主持有的静态私钥与重建公钥一致（对应产线证书/EUI/私钥四者匹配要求）。

信任与吊销：`ecqv::TrustStore` 以签发者 EUI-64 索引 `Q_CA`；
`ecqv::RevocationList` 支持按序列号或主体 EUI-64 吊销。签发者不在锚点返回
`UntrustedIssuer`，命中吊销返回 `CertificateRevoked`。

## CBKE 四步握手与密码推导

报文载荷（均为大端二进制，另提供 `cbke_wire` 帧编解码）：

1. `Initiate Key Establishment`（I→R）：`u16 suite | u16 cert_len | Cert_I | E_I(65B 未压缩)`。
2. `Ephemeral Data`（R→I）：`u16 suite | u16 cert_len | Cert_R | E_R(65B)`。
3. `Confirm Key Data`（I→R）：`MacU = HMAC-SHA256(MacKey, T || "CBKE-Confirm-MacU-v1")`。
4. `Confirm Key Data`（R→I）：`MacV = HMAC-SHA256(MacKey, T || "CBKE-Confirm-MacV-v1")`。

转录 `T` 以长度前缀域分隔串开头，依次绑定：双方 EUI-64（I 在前 R 在后）、
`E_I`/`E_R` 的 65 字节规范 SEC1 编码、`SHA-256(Cert_I)`/`SHA-256(Cert_R)`。

ECMQV（P-256 余因子 h=1）：

```
w(P) = 2^128 + (x(P) mod 2^128)
u_I  = e_I + w(E_I)·d_I (mod n)
Z    = x( u_I · (E_R + w(E_R)·Q_R) )
u_R  = e_R + w(E_R)·d_R (mod n)
Z    = x( u_R · (E_I + w(E_I)·Q_I) )      // 两侧一致
```

密钥派生使用 HKDF-SHA-256（RFC 5869）：`salt = SHA256(DOMAIN || ":KDF-SALT")`、
`PRK = HMAC(salt, Z)`，`info = T`，展开 48 字节得到
`MacKey = OKM[0..32)`（32B）与会话链路密钥 `KeyData = OKM[32..48)`（16B）。

确认标签以常量时间比较核验；方向标签 `MacU/MacV` 相互域分离，
防止确认报文跨方向重放。

### 状态机与密钥导出门禁

`CbkeEndpoint` 按角色维护
`Idle → InitiateSent/InitiateReceived → EphemeralSent/ConfirmUSent → Established/Failed`。
`key_material()` 仅在本地已验证对端显式密钥确认后返回：
发起方在验证 `MacV` 后进入 `Established`；响应方在验证 `MacU` 并生成 `MacV`
后进入 `Established`。任何乱序调用、角色错用或未确认即取密钥均返回
`Error::StateViolation`。处理过程中命中安全校验失败会进入 `Failed` 终态。

## 攻击拦截与测试映射

| 威胁 | 库内拦截点 / 错误码 | 回归测试 |
|---|---|---|
| 签发者不在信任锚 | `verify_certificate` → `UntrustedIssuer` | `test_untrusted_issuer_and_revocation_handshake`、`test_ecqv_certificate_reconstruction` |
| 证书已吊销（序列号/EUI） | `RevocationList` → `CertificateRevoked` | 同上 |
| 证书字段/扩展畸形、曲线套件不支持 | `parse_certificate` → `BadCertificate`/`UnsupportedSuite` | `test_ecqv_certificate_reconstruction` |
| 临时点坐标越界 | `decode_point` 范围检查 → `PointOutOfRange` | `test_p256_point_rejection`、`test_invalid_ephemeral_points` |
| 临时点不在曲线上 | 曲线方程校验 → `PointNotOnCurve` | 同上 |
| 压缩点前缀/长度非法 | `decode_point` → `BadPointEncoding` | `test_p256_point_rejection`、`test_bad_cert_point_prefix` |
| 反射攻击（回发己方临时公钥） | 接收路径相等性检查 → `ReflectionAttack` | `test_reflection_attack` |
| 篡改 EUI-64 制造未知密钥共享/冒充 | 转录与 ECMQV 绑定身份，MacU 校验失败 → `MacVerificationFailed` | `test_eui_tamper_and_mac_binding` |
| 篡改/重放确认 MAC、MacU 当 MacV | 常量时间 HMAC 校验 + 方向标签 → `MacVerificationFailed` | `test_eui_tamper_and_mac_binding` |
| 未确认提前导出 KeyData / 乱序跳转 | 状态门禁 → `StateViolation` | `test_state_machine_transitions` |

## 正确性交叉核对

- SHA-256/HMAC 使用标准已知向量（空串、`abc`、RFC 4231 Case 1）。
- P-256 标量乘命中 NIST 标准向量
  `d = C9AFA9D8…F6721 → Q = 60FED4BA…F29FB6 / 7903FE10…462299`，
  并与系统 OpenSSL/Node crypto 的 `1G/2G/3G/5G` 一致。
- ECMQV 固定向量由 `tools/reference_vectors.js`（独立 BigInt 仿射实现）生成，
  C++ 测试断言 `Z = 63d46027148ed7795b09f5b7040b4b176580e3c667d8f4656fe5d42640bae182`，
  且发起/响应两侧相同。
- 24 组确定性随机 CA/证书/临时标量的完整四步握手均成功且两端
  `MacKey`、`KeyData` 完全一致。

## 宿主集成要点

```cpp
cbke::ecqv::TrustStore trust;                 // 装入 CA 的 EUI-64 与 Q_CA
trust.add_anchor(ca_eui, ca_public_point);
cbke::ecqv::RevocationList revocation;        // 可选吊销列表

cbke::EndpointConfig cfg;
cfg.role = cbke::Role::Initiator;
cfg.static_private = reconstructed_d_U;       // 与本机证书 Q_U 匹配
cfg.own_certificate = cert_wire_bytes;
cfg.trust = &trust;
cfg.revocation = &revocation;

auto endpoint = cbke::CbkeEndpoint::create(cfg).value();
auto initiate = endpoint.build_initiate();    // 步骤 1，经宿主链路发出
// ... 收到对端 Ephemeral 后：
auto confirm_u = endpoint.handle_ephemeral(ephemeral_wire).value(); // 步骤 3
// ... 收到 MacV 后：
endpoint.handle_confirm_v(confirm_v_wire);
auto keys = endpoint.key_material().value();  // 仅 Established 后可用
// keys.mac_key (32B) 用于后续确认/校验，keys.key_data (16B) 为会话链路密钥
```

所有失败均以 `cbke::Error` 错误码返回（`Result<T>` 或 `Error` 状态），
不使用异常跨越安全边界；宿主可按错误码决定丢弃报文、记录告警或终止会话。
