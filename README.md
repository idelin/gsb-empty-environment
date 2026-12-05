# RSVP Integrity Authentication

面向骨干网 RSVP 资源预留控制面的纯 C++17 协议校验库，无外部依赖。实现
RFC 2747 的 RSVP INTEGRITY/CHALLENGE 对象与 RFC 3097 的
`INTEGRITY_RESPONSE` 消息类型（25），并使用内置 HMAC-SHA-256 认证完整
RSVP 报文。

## 实现内容

- INTEGRITY 对象：Class 4 / C-Type 1，Flags（HF）、48 位 Key Identifier、
  64 位 Sequence Number（高 32 位重启纪元、低 32 位报文计数）、32 字节
  HMAC-SHA-256 摘要。
- 签名时先将摘要槽清零，再对完整 RSVP 报文（公共头、所有对象、清零后的
  INTEGRITY 对象）计算 HMAC；验签时使用同一清零规则和常量时间摘要比较。
- CHALLENGE 对象：Class 64 / C-Type 1，48 位 Key Identifier、32 位随机
  Cookie。Challenge 消息类型为 11，Response 消息类型为 25。
- 每个对端维护发送密钥、接收密钥、各密钥独立的重放窗口、待处理 Cookie
  和已消费 Cookie。
- 密钥轮换时旧发送密钥立即退出发送，但可在配置的接收重叠时间窗内继续
  验签；超过窗口后返回 `KeyExpired`。
- 节点重启递增 32 位重启纪元并清空接收状态；重启后的首个有效报文或检测
  到纪元变化、序列回退时，自动生成 Challenge。合法 Response 完成握手后
  同步序列状态。

## 严格拒绝条件

- 报文头/对象长度、版本、保留位、INTEGRITY 保留标志或 CHALLENGE 保留位
  非法。
- 同一报文出现多个 INTEGRITY 对象，或握手报文出现额外/重复对象。
- 摘要不匹配、未知/已撤销/未生效/过期的密钥。
- 64 位序列号达到 `UINT64_MAX` 后回绕，或未经握手的 64 位/纪元回退。
- 接收窗口内重复报文，以及超出窗口的旧序列重放。
- 未知、过期或已消费的挑战 Cookie；即使攻击者使用有效密钥签名，Cookie
  与待处理 Challenge 不匹配也会被拒绝。
- 必须认证时缺少 INTEGRITY、摘要失败后试图降级为明文，或
  `revokeAuthentication()` 后的一切降级报文。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标为 `rsvp_auth`（别名 `rsvp_auth::rsvp_auth`）。测试覆盖 RFC 4231
HMAC-SHA-256 向量、摘要清零规则、Challenge/Response 同步、Cookie 过期与
重放、密钥轮换重叠窗口、序列回绕/回退、多 INTEGRITY 对象和认证撤销。

## 宿主集成

```cpp
#include "rsvp_auth.h"

rsvp::auth::SessionConfig config;
config.replay_window = 64;
config.challenge_timeout_ms = 5000;

rsvp::auth::SessionManager sessions(config);

rsvp::auth::KeyMaterial key;
key.key_id = 0x123456789abcULL;       // 48 位
key.secret = { /* 32 字节或更长的共享密钥材料 */ };
sessions.addKey("peer-address", key, now_ms);

auto out = sessions.buildAuthenticatedMessage(
    "peer-address", rsvp::auth::MessageType::Path, objects, now_ms);
if (!out) {
    // out.error 为 AuthError，详细原因见 out.detail。
}

auto in = sessions.receive("peer-address", wire_bytes, now_ms);
if (!in.accepted) {
    // 对端失步时 in.challenge_to_send 包含待发送的 Challenge。
    // 收到 Challenge 时 in.response_to_send 包含已签名的 Response。
}
```

`SessionManager` 不自行收发网络报文，也不使用隐式系统时间；`now_ms` 由
宿主传入，便于控制面统一时钟和测试。单个 `SessionManager` 实例不做跨线程
同步，宿主应按会话串行化调用。
