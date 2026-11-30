# wg_noise

可嵌入的 C++17 WireGuard `Noise_IKpsk2` 握手、Cookie 防 DoS 与传输层防重放库。
密码原语通过 `wg::CryptoSuite` 注入；仓库同时提供自包含的参考实现
（BLAKE2s、HMAC-BLAKE2s/KDF、X25519、ChaCha20-Poly1305、
XChaCha20-Poly1305）供测试使用。

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库和测试均以 `-Wall -Wextra -Wconversion -Werror` 编译。

## Layout

- `include/wg/crypto.hpp`：注入接口 `Hash32`、`Dh25519`、`Aead`、`RandomSource`
- `include/wg/crypto_reference.hpp`：参考密码实现，可传入固定种子做确定性测试
- `include/wg/noise.hpp`：纯 `Noise_IKpsk2` 转录状态机
- `include/wg/handshake.hpp`：`HandshakeInitiator` / `HandshakeResponder`
- `include/wg/cookie.hpp`：MAC1/MAC2、Cookie 回复、120 秒密钥轮换
- `include/wg/tai64n.hpp`：TAI64N 编解码与按静态公钥索引的严格递增表
- `include/wg/replay.hpp`：2048 位无符号滑动窗口
- `include/wg/session.hpp`：传输层计数器、AEAD、超限失效与密钥清零

## Usage

```cpp
#include "wg/wireguard.hpp"

wg::ReferenceCrypto crypto_a(1);       // 测试用确定性 RNG
wg::ReferenceCrypto crypto_b(2);

wg::StaticKeyPair a{};
a.private_key.fill(0x11);
crypto_a.dh.public_key(a.public_key, a.private_key);

wg::StaticKeyPair b{};
b.private_key.fill(0x22);
crypto_b.dh.public_key(b.public_key, b.private_key);

wg::Key psk{};
psk.fill(0xA5);

wg::HandshakeInitiator initiator(crypto_a.suite(), a, b.public_key, psk);
wg::HandshakeResponder responder(crypto_b.suite(), b, a.public_key, psk,
                                 1000);
responder.set_high_load(true);         // 开启后缺失有效 MAC2 只回 Cookie

auto initiation =
    initiator.create_initiation(0x11223344, wg::tai64n_now());
auto result = responder.handle_initiation(
    initiation, wg::SourceEndpoint::ipv4({{192, 0, 2, 1}}, 51820), 1000);

if (result.status == wg::HandshakeStatus::CookieReply) {
    initiator.handle_cookie_reply(result.packet);
    initiation = initiator.create_initiation(0x11223344, wg::tai64n_now());
    result = responder.handle_initiation(
        initiation, wg::SourceEndpoint::ipv4({{192, 0, 2, 1}}, 51820), 1001);
}

if (result.status == wg::HandshakeStatus::Accepted) {
    auto initiator_session =
        initiator.handle_response(result.packet, 1001);
    auto responder_session = std::move(result.session);

    auto frame = initiator_session->encrypt({1, 2, 3}, 1002);
    std::vector<std::uint8_t> plaintext;
    responder_session->decrypt(frame, 1002, plaintext);
}
```

## Protocol Notes

- 初始 `chaining_key = BLAKE2s(CONSTRUCTION)`，
  `hash = BLAKE2s(chaining_key || IDENTIFIER)`。
- 发起包按 `ephemeral -> static -> timestamp` 更新转录；
  响应包按 `ephemeral -> ee -> se -> PSK -> empty` 更新转录。
- 每个握手字段的 AEAD nonce 为 0；传输层 nonce 使用 64 位计数器。
- TAI64N 为 8 字节大端秒数（`2^62 + 10 + Unix seconds`）加 4 字节大端纳秒。
  接收侧以解密得到的静态公钥为索引，只有严格更大的时间戳才更新表。
- MAC1 始终校验；高负载时 MAC2 缺失或错误返回 64 字节 XChaCha20-Poly1305
  Cookie 回复，且在完成该判断前不执行任何 DH。
- Cookie 密钥每 120 秒轮换；Cookie 输入绑定
  `SourceEndpoint`（地址长度、地址字节、端口）。
- 传输窗口为 2048 位：最高序号 `N` 与 `N-2047` 可接收，`N-2048` 已越界；
  大跨度跳跃会清空旧位图。
- `REJECT_AFTER_MESSAGES = 2^64 - 2^13 - 1`，
  `REJECT_AFTER_TIME = 180s`；达到任一限制即失效并清零发送/接收密钥。

## Tests

`tests/test_main.cpp` 是无外部依赖的确定性测试，覆盖：

- BLAKE2s、Poly1305、ChaCha20-Poly1305 RFC 向量，X25519 RFC 7748 向量，
  XChaCha20-Poly1305 回环与篡改；
- 完整握手、双向传输、错误 PSK、响应伪造不污染发起方状态；
- 握手包重放、相同/更旧 TAI64N 拒绝、按静态公钥隔离的时间戳表；
- 高负载无 MAC2 时零 DH 并返回 Cookie；Cookie 回复解密后重试成功；
- Cookie 120 秒轮换、端点绑定、旧 MAC2 失效；
- 2048 位窗口的 `N`、`N-2047`、`N-2048`、重复、乱序、大跳跃边界，
  并与集合模型做确定性随机交叉验证；
- 传输帧乱序、重复、篡改拒收，180 秒超时与消息上限触发密钥清零。

## Security Scope

参考密码实现用于本库自测与离线集成，不替代经过审计的生产密码库。
生产环境可通过 `CryptoSuite` 注入 BoringSSL/libsodium 等实现；
`TransportSession` 与 `NoiseHandshake` 在析构、失效和超限时使用
volatile 写显式清零密钥材料。
