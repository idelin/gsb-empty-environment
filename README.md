# MS-CHAPv2 离线核验库

纯 C++17、零外部密码依赖的可嵌入核验库，面向 PPP / PEAP-MSCHAPv2
接入网关。库不内置 MD4、SHA-1 或 DES 实现，而是要求宿主注入经过审计的
密码原语回调，以避免隐式绑定系统加密库。

## 安全行为

- 严格按大端序校验 `Code`、`Identifier`、`Length` 和 `Value-Size`。
- Challenge 只接受 16 字节 `AuthenticatorChallenge` 和非空 `Name`。
- Response 只接受 `Value-Size=49`：16 字节 `PeerChallenge`、8 字节全零
  保留区、24 字节 `NT-Response`、`Flags=0`。
- 拒绝 MS-CHAPv1/LM 回退布局、非零保留区、非零 Flags 和全零 NT-Response。
- Success/Failure 仅接受 `S/M/E/R/C/V` 字段；重复或未知字段直接拒绝；
  任何出现的 `V` 必须恰为 `3`，Failure 必须携带 `V=3`。
- Success 的 `S` 必须为 `S=` 加 40 个十六进制字符；核验时与本地计算值做
  常量时间比较。
- 防重放缓存将服务端和客户端挑战放入同一集合：两者不可重复，也不可相等；
  反射/重放/缓存耗尽均失败关闭。缓存应在多个认证会话间共享。
- 状态机禁止跳过 Challenge、Response 或双向 Success 核验；Identifier 必须
  全程一致。

库刻意不提供 40/56 位 MPPE 弱密钥派生选项，仅导出 RFC 3079 的 128 位
双向会话密钥。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
cmake --install build --prefix /path/to/prefix
```

安装后可通过 `find_package(mschapv2 CONFIG REQUIRED)` 引入
`mschapv2::mschapv2`。测试使用独立的 MD4/SHA-1/DES 参考实现，覆盖
RFC 2759/3079 官方互操作向量、合法双向认证、密钥派生、报文长度/保留位/
Flags 畸变、挑战重放与反射、伪造 `AuthenticatorResponse`、`V=2` 降级和
MS-CHAPv1/LM 回退阻断。

## 宿主密码回调

```cpp
#include "mschapv2/mschapv2.h"

mschapv2::CryptoBackend backend;
backend.md4 = {/* context */, md4_callback};       // 输出 16 字节
backend.sha1 = {/* context */, sha1_callback};     // 输出 20 字节
backend.des_encrypt = {/* context */, des_callback}; // key/input/output 各 8 字节
```

回调返回 `false` 表示失败。DES 回调收到的密钥已经按 RFC 2759 从 56 位
密钥块扩展为 8 字节包含奇校验位的 DES 密钥；密文块为单个 8 字节 ECB 块。
回调不得抛异常。

密码 API 接受 UTF-8，库负责转换为 UTF-16LE 后交给 MD4。也可使用
`nt_password_hash_utf16le()` 直接传入 UTF-16LE 字节。ChallengeHash 使用的
用户名按 RFC 2759 去掉最后一个 `\` 前的域前缀；如宿主需自定义用户名语义，
可调用底层 `challenge_hash()` / `generate_nt_response_from_hash()`。

## 四阶段仲裁示例

```cpp
mschapv2::ReplayGuard replay;
mschapv2::HandshakeVerifier verifier(backend, replay);

auto challenge = verifier.accept_challenge(challenge_packet);
if (!challenge) {
    return reject(challenge.error());
}

auto verified = verifier.accept_response(response_packet, password_utf8);
if (!verified) {
    return reject(verified.error());
}
// 服务端把 expected_authenticator_response_text（"S=<40 hex>"）写入
// Code=3 Success 报文发给客户端。
// verified->master_key / verified->session_keys 可交给 MPPE 层。

// 离线完整双向仲裁时，再把实际 Success 交回状态机核验服务器证明：
auto session = verifier.accept_success(success_packet);
if (!session) {
    return reject(session.error());
}
```

也可用 `accept_response_hash()` 校验部署侧保存的 16 字节 NT 密码哈希，
避免在网关内存中保留明文密码。若只需一次性仲裁完整成功流程，可调用
`verify_handshake()`。

Challenge 的随机性生成不属于本库职责；宿主必须使用密码学安全的随机源，
且不得在失败路径复用挑战。`ReplayGuard` 只负责检测重复，不生成随机数。
