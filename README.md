# EAP-IKEv2 认证引擎（C++17）

一个不依赖 OpenSSL 或其他第三方密码库的纯 C++17 EAP-IKEv2 引擎，可嵌入 RADIUS/AAA
服务端或客户端接入层，由 EAP 方法调度器直接驱动。实现覆盖 RFC 5106 的 EAP-IKEv2
封装、`IKE_SA_INIT`/`IKE_AUTH`、受保护结果指示（Protected Result Indication, PRI）、
`M`/`L`/`I` 标志分片与重组、双向 `AUTH`、`SK` 加密完整性校验，以及绑定 nonce 和双方
身份的 `MSK`/`EMSK`/`Session-ID` 派生。

## 构建与验证

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/eap_ikev2_demo
```

测试程序包含 60 项检查，覆盖 SHA-256/HMAC、AES-256-CBC、RFC 7748 X25519 向量、
完整四阶段环回、24 字节强制分片、分片溢出/交错、EAP Identifier 不匹配、`SK` 篡改、
错误凭据、明文 EAP-Success 降级和重放帧中止。

## 集成方式

每个认证会话创建一个 `EapIkeEngine` 实例；该对象不是线程安全的，调度器应对同一会话
串行调用。服务端调用 `start()` 生成首个 EAP Request，随后把调度器收到的原始 EAP 帧
传入 `handleFrame()`；客户端把服务端 Request 传入同一接口并返回响应。

```cpp
#include "eap_ikev2/engine.hpp"

using namespace eap_ikev2;

EngineConfig serverConfig;
serverConfig.role = Role::Server;
serverConfig.localIdentity = bytesFromText("radius.example");
serverConfig.expectedRemoteIdentity = bytesFromText("client.example");
serverConfig.serverCredential = bytesFromText("server-key");
serverConfig.peerCredential = bytesFromText("peer-key");
// 不设置 randomSource 时使用系统随机源；测试可注入 DeterministicRandom。

EapIkeEngine server(std::move(serverConfig));
EngineOutput initial = server.start();
// 将 initial.frames[0] 作为 EAP-Request/49 发送给对端。

EngineOutput authResponse = server.handleFrame(peerFrame);
if (authResponse.completed) {
    // authResponse.frames[0] 是仅在全部验证通过后生成的 EAP-Success。
    const SessionKeys& keys = *authResponse.keys;
    // keys.msk 为 64 字节，keys.emsk 为 64 字节，keys.sessionId 为 32 字节。
}
```

客户端配置中交换本地/期望身份：

```cpp
EngineConfig peerConfig;
peerConfig.role = Role::Peer;
peerConfig.localIdentity = bytesFromText("client.example");
peerConfig.expectedRemoteIdentity = bytesFromText("radius.example");
peerConfig.serverCredential = bytesFromText("server-key");
peerConfig.peerCredential = bytesFromText("peer-key");

EapIkeEngine peer(std::move(peerConfig));
EngineOutput reply = peer.handleFrame(serverRequestFrame);
```

`handleFrame()` 通常返回一个待发送 EAP 帧。分片阶段它会自动返回 RFC 5106 风格的
分片 ACK；调度器只需按普通 EAP Request/Response 配对传递输出帧。所有协议或密码校验
失败都会抛出 `EngineError`，引擎随即进入 `Phase::Failed` 并清除会话密钥，后续调用
不再推进会话。

## 协议阶段

1. `IKE_SA_INIT`：服务端（IKE initiator）发送 `SA + KE(Curve25519) + Ni`；客户端
   （IKE responder）返回 `SA + KE + Nr`。双方完成 X25519、nonce/SPI 绑定和 IKE
   密钥计划。
2. `IKE_AUTH` 发起方证明：服务端发送 `SK{IDi, AUTH_i}`；客户端先验证 EAP/IKE 完整性
   与 `SK` ICV，再常量时间校验服务端 `AUTH` 和身份。
3. `IKE_AUTH` 响应方证明与 PRI：客户端发送 `SK{IDr, AUTH_r, PRI}`；服务端验证 `SK`、
   客户端 `AUTH`、身份、PRI MAC、Session-ID 和 PRI nonce 重放缓存。
4. 受保护完成与 EAP-Success：服务端仅在双方 `AUTH` 与 PRI 均验证后生成 EAP-Success；
   客户端仅在已验证服务端 `AUTH`、处于等待 Success 状态且 Identifier 匹配时接受
   EAP-Success，否则按明文结果降级原子中止。

## 线格式与密码 Profile

- EAP Type：`49`（EAP-IKEv2）。
- EAP-IKEv2 Flags：`L=0x80`（存在 4 字节全长 Message Length）、`M=0x40`（还有分片）、
  `I=0x20`（存在 16 字节截断 HMAC-SHA256 EAP ICV）。
- IKEv2 头：28 字节，版本 `0x20`；`IKE_SA_INIT=34`、`IKE_AUTH=35`；Message ID 分别为
  `0` 和 `1`；发起方/响应方标志为 `0x08`/`0x20`。
- 固定可测试套件：`AES-256-CBC`（IKE transform 12，密钥长度 256）、`HMAC-SHA256` PRF
  （4）、`HMAC-SHA256-128` 完整性（5，标签截断 16 字节）、`Curve25519` DH（31）。
- `AUTH` 使用 PSK MAC 方法（auth method `1`）和 Key ID 身份类型（`9`）；证明输入包含
  双方身份、方向标签和完整交换转录。
- `SK` 采用 encrypt-then-MAC：先校验覆盖加密载荷头、IV 与密文的 HMAC，再进行
  AES-CBC 解密和填充检查。

密钥派生：

```text
SKEYSEED = HMAC(Ni | Nr, X25519(local_private, peer_public))
IKE_KEYMAT = PRF+(SKEYSEED, Ni | Nr | SPIi | SPIr, 160)
           = SK_d | SK_ai | SK_ar | SK_ei | SK_er
EAP_KEYMAT = PRF+(SK_d,
                 "EAP-IKEv2/EAP-KEYS/IDENTITY-BOUND/v1"
                 | Ni | Nr | IDi | IDr, 160)
           = MSK[0:64] | EMSK[64:128] | Session-ID[128:160]
PRI_KEY   = HMAC(EMSK, "EAP-IKEv2/PRI-KEY/v1")
```

该 Profile 是本引擎内置的自包含互操作子集；EAP/IKE 封装和状态约束按 RFC 5106 与
RFC 5996 实现，但不宣称与任意启用证书、其他算法套件或 RFC 5106 可选信道绑定扩展的
第三方实现直接互通。

## 安全约束

- EAP Identifier 与未决 Request 严格匹配；服务端拒绝错配响应，客户端校验 Success ID。
- 重组器要求首片携带 `L` 和全长；连续分片长度只能增长到声明值；声明总长变化、
  超额拼接、片数超限、活动流中插入新首片或末片长度不足均立即中止。
- 所有认证标签、PRI MAC、Session-ID 和身份比较使用常量时间比较。
- 每个完整 IKE 消息记录 SHA-256 指纹；重复消息按重放处理；PRI nonce 单独去重。
- 密钥和会话材料在失败路径中清除；失败会话不可恢复或继续放行 Success。
- 随机数通过可注入的 `RandomSource` 抽象；生产默认使用 `std::random_device`，
  测试使用确定性随机源。

## 目录

- `include/eap_ikev2/common.hpp`、`src/common.cpp`：字节序、Reader/Writer、错误和常量时间比较。
- `include/eap_ikev2/crypto.hpp`、`src/crypto.cpp`：SHA-256、HMAC、PRF+、AES-256-CBC、随机源。
- `src/x25519.cpp`：纯 C++17 Curve25519 标量乘法。
- `include/eap_ikev2/framing.hpp`、`src/framing.cpp`：EAP-IKEv2 帧、M/L/I、重组和分片发送。
- `include/eap_ikev2/ike.hpp`、`src/ike.cpp`：IKEv2 头、载荷链、SA Profile、ID/AUTH/PRI。
- `include/eap_ikev2/engine.hpp`、`src/engine.cpp`：角色状态机、密钥计划、校验和会话输出。
- `tests/test_engine.cpp`：无外部测试框架的单元/攻击回归测试。
- `examples/loopback_demo.cpp`：双引擎环回与小分片演示。
