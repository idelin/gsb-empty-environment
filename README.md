# ZRTP handshake verifier

一个零第三方依赖的 C++17 库，用于离线解码和仲裁 ZRTP（RFC 6189）DH/ECDH
握手报文。库不执行网络 I/O，也不依赖 OpenSSL、libsodium 等外部密码库；SHA-256、
HMAC-SHA-256 可以由宿主注入。仓库同时提供一份可审计的默认 SHA-256/HMAC
实现和 AES-128/256-CFB Confirmation 解密实现，便于测试和嵌入式集成。

## 安全不变量

- 严格验证 12 字节 ZRTP 头、12 字节消息头、1 至 3 字节可变字段边界以及
  CRC-32C（Castagnoli，多项式 `0x1EDC6F41`，反射实现多项式 `0x82F63B78`）。
- `Length` 是消息字数，包含 3 字消息头，不包含 12 字节 ZRTP 头和末尾 CRC。
  包总长为 `12 + Length * 4 + 4`。
- Hello 的变长算法列表按 `hc/cc/ac/kc/sc` 计数解析，计数、保留位和消息边界
  任一不合法即拒绝。
- 收到 Commit 时立即验证 `SHA-256(H2) == Hello.H3`，并用 H2 复验 Hello 尾部
  8 字节 MAC。这使已发送 Hello 之后的套件剥离无法通过 CRC 重算掩盖。
- 收到 DHPart2 时验证 `SHA-256(H1) == Commit.H2`、以 H1 复验 Commit MAC，
  并验证 `hvi == SHA-256(DHPart2 message || responder Hello message)`。
- 收到 DHPart1 时用 `H2=H(H1)`、`H3=H(H2)` 将 responder H1 回溯到 responder
  Hello H3；收到 Confirm1 时验证 `SHA-256(H0) == H1` 并以 H0 复验 DHPart1
  MAC。
- 收到 Confirm2 时再次验证 `SHA-256(H0) == H1` 并以 H0 复验 DHPart2 MAC。
- 只有两端的四级链、Commit/Hello/DHPart MAC、`hvi` 和 Confirm 均通过后，
  公共 `derive_keys()` 才允许输出 `s0`、`zrtpkeyi/r`、`mackeyi/r` 和 SAS。
- Commit 中的算法必须同时出现在双方的 Hello 列表中；任何未协商/降级选择均拒绝。
- 两个 Commit 同时出现时，按 RFC 6189 丢弃较低 `hvi`；若 `hvi` 完全相同，
  以较大的 96 位 ZID 作确定性破局。
- Retained Secret 的 rs1/rs2 ID 按 `HMAC(secret, "Initiator"/"Responder")`
  左截 64 位匹配；`ReplayGuard` 可按 `(peer ZID, hvi)` 拒绝重复完整会话。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

在只安装了独立 Command Line Tools、但无法查询 `xcode-select` 的 macOS 环境中，
`CMakeLists.txt` 会自动指向 `/Library/Developer/CommandLineTools/usr/bin` 下的
`ar`/`ranlib`。

## 快速使用

```cpp
#include <zrtp/zrtp.hpp>

zrtp::CryptoCallbacks crypto = {
    [](zrtp::ByteView data) { return host_sha256(data); },
    [](zrtp::ByteView key, zrtp::ByteView data) {
        return host_hmac_sha256(key, data);
    }};

auto packet = zrtp::parse_packet(zrtp::ByteView(datagram));
if (!packet) {
    // packet.error().code / message / offset
}

zrtp::VerifierConfig config;
config.crypto = crypto;
config.dh_result = dh_result_from_your_dh_engine;
config.retained_secrets = &your_retained_secret_cache;
config.replay_guard = &your_replay_guard;

zrtp::HandshakeVerifier verifier(config);

// Speaker 表示该报文由哪一端发送。离线仲裁完整双向报文序列时可依次输入：
// Initiator Hello, Responder Hello, Initiator Commit, Responder DHPart1,
// Initiator DHPart2, Responder Confirm1, Initiator Confirm2。
verifier.ingest(zrtp::Speaker::Initiator, *packet);

if (verifier.complete()) {
    auto keys = verifier.derive_keys();
    if (keys) {
        // keys.value().zrtp_key_initiator / zrtp_key_responder
        // keys.value().mac_key_initiator  / mac_key_responder
        // keys.value().sashash / sas_word (32-bit), keys.value().sas (4 chars)
    }
}
```

不注入回调时，`VerifierConfig::crypto` 为空会自动使用 `default_crypto()`。
生产宿主应注入硬件加速或经认证的密码实现；所有回调异常都会被转换为
`ErrorCode::CryptoFailure`，不会越过状态机。

## 消息格式

`Packet::message` 是从 `0x505A` 开始、到 CRC 之前的“ZRTP 消息”字节，
不含 12 字节 ZRTP 头。链上 MAC 和 `hvi` 均使用该表示，符合 RFC 6189
对“整个消息而非整个包”的定义。

标准布局：

- Hello：version、4 字 Client ID、H3、96 位 ZID、flags、五组算法列表、尾部
  2 字 MAC。
- Commit：H2、96 位 ZID、五个选定算法、hvi、尾部 2 字 MAC。
- DHPart1/DHPart2：H1、可变 DH/ECDH public value、rs1/rs2/aux/pbx 四个 64 位
  ID、尾部 2 字 MAC。
- RFC Confirm1/Confirm2：2 字 `confirm_mac`、16 字节 CFB IV、40 字节加密体
  （H0、flags、cache expiry）。`confirm_mac = MAC(mackey, ciphertext)`，加密键为
  `zrtpkey`。当提供 `s0` 或 `DHResult` 时，`HandshakeVerifier` 会自动完成
  AES-CFB 解密和验证；也可通过 `ingest_confirm()` 注入已解密的 H0/flags。

测试还提供一种纯明文 verification-profile Confirm：H0、flags、cache expiry、
尾部 MAC。它用于不执行 AES 的离线核验/模糊测试，不作为互通线格式。

## 密钥派生

`KDF(KI, Label, Context, L)` 按 RFC 6189/NIST SP 800-108 实现：

```text
HMAC-SHA256(KI, 0x00000001 || Label || 0x00 || Context || L)
```

其中 `L` 为 32 位大端输出位数。`Context = ZIDi || ZIDr || total_hash`。

```text
total_hash = SHA-256(Hello_R || Commit || DHPart1 || DHPart2)
s0         = SHA-256(1 || DHResult || "ZRTP-HMAC-KDF" ||
                     ZIDi || ZIDr || total_hash ||
                     len(s1)||s1 || len(s2)||s2 || len(s3)||s3)
zrtpkeyi/r = KDF(s0, "Initiator/Responder ZRTP key", Context, cipher bits)
mackeyi/r  = KDF(s0, "Initiator/Responder HMAC key", Context, 256)
sashash    = KDF(s0, "SAS", Context, 256)
```

`sas_word` 取 `sashash` 的前 32 位。`sas` 取前 20 位、每 5 位映射一个字符，
使用 RFC 6189 的 z-base-32 字母表（默认）；也提供
`encode_sas_rfc4648()` 作为明确标记的替代渲染。

DH 大数运算不属于“报文核验”职责：调用方完成 DH/ECDH 后通过
`VerifierConfig::dh_result` 或 `provide_dh_result()` 注入固定宽度大端
DHResult；也可以直接注入已经计算的 `s0`。

## 错误模型

所有解析和状态机接口返回 `Result<T>` 或 `Status`，不抛出协议错误。错误包含
`ErrorCode`、可读消息和字节偏移。常见错误：

- `CrcMismatch` / `LengthMismatch` / `SuiteListOverflow`
- `HashChainMismatch` / `MacMismatch` / `HviMismatch`
- `InvalidTransition` / `RoleConflict` / `SameZid`
- `RetainedSecretMismatch` / `ReplayDetected`
- `NotComplete` / `KeysUnavailable`

一次失败后 verifier 进入 `Failed`，不接受任何后续报文。

## 测试覆盖

`tests/test_zrtp.cpp` 使用独立测试驱动，不引入第三方测试框架，覆盖：

- SHA-256、HMAC-SHA256、AES-128/256 与 CRC-32C 标准向量；
- 完整双向握手、`s0`/`zrtpkeyi/r`/`mackeyi/r`/SAS 派生；
- CRC 篡改、长度不匹配和未对齐载荷拒绝；
- Hello 套件降级被 H2 MAC 事后捕获；
- Commit `hvi` 失配；
- Confirm H0 链篡改、保留位篡改、非法状态跃迁；
- 双 Initiator 的 `hvi`/ZID 冲突仲裁；
- RFC 加密 Confirm 自动解密与验证；
- rs1 匹配、错误 rs1 ID 拒绝以及 hvi 重放拒绝。
