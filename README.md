# EAP-NOOB C++17 服务端认证库

面向物联网零接触入网网关的嵌入式 C++17 EAP-NOOB（RFC 9140）服务端状态机与校验库。
实现只依赖 C++ 标准库，内置严格 JSON 解析、SHA-256、HMAC-SHA256、Base64URL、
恒定时间比较、RFC 9140 规范化 17 元素数组、Hoob/NoobId/MACp/MACs/MACp2/MACs2
构造以及 Kz/Kms/Kmp 等密钥材料派生；ECDH 共享密钥通过可注入回调接入外部实现。

## 目录

- `include/eap_noob/eap_noob.hpp`：公共 API、消息类型、配置、会话与关联存储。
- `include/eap_noob/json.hpp`：保留原始 JSON 词法片段的严格 JSON 解析器。
- `src/json_codec.cpp`：JSON 解析、重复键拒绝、转义与序列化辅助。
- `src/crypto.cpp`：SHA-256、HMAC-SHA256、Base64URL、恒定时间比较。
- `src/eap_noob.cpp`：RFC 9140 规范化、KDF、OOB 解析和服务端状态机。
- `tests/test_eap_noob.cpp`：无第三方测试框架的单元/流程测试。
- `CMakeLists.txt`：构建静态库 `eap_noob` 和测试可执行文件。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接运行：

```sh
./build/eap_noob_tests
```

测试当前包含 154 项检查，覆盖：

- SHA-256/HMAC-SHA256 已知向量和 RFC 9140 规范化数组独立向量。
- 首次 OOB 带外完成、Hoob 校验、NoobId 校验和 MACp 恒定时间验证。
- RFC 9140 IANA Type 1/2/3/4/5/6 完整流程。
- 已注册设备的 Type 5/6/7 重连认证、MACp2/MACs2 和持久关联更新。
- `Dir` 位篡改、非法方向值、方向能力不匹配和 OOB URL 查询解析。
- PeerId、Realm/NAI 跨会话与持久关联错配。
- 重连密码套件降级拦截和同套件重连。
- 越阶段跳转、重复/缺失 JSON 字段、重复对象键、非法 JSON、非法 Type。
- 错误 MACp、错误 NoobId、Base64URL/长度约束和重放 Type=7。

## Type 编号说明

题目描述使用网关阶段编号 `1..7`，库默认 `TypeNumbering::GatewayStage`：

| Type | 阶段 | 服务端处理 |
|---:|---|---|
| 1 | 初始通用发现 | `PeerState`、`Realm`、可选/新分配 `PeerId` |
| 2 | 初始交换 | 版本/套件/方向/`PeerInfo` 协商，以及 `PKp`/`Np` |
| 3 | 等待探测 | 校验 `PeerState=1`，返回 `SleepTime` |
| 4 | 首次完成 | 校验 `NoobId` 与 `MACp`，返回 `MACs` 和持久关联 |
| 5 | 重连协商 | 校验持久 `PeerId/Realm`、版本、套件降级和 `PeerState=3` |
| 6 | 重连密钥交换 | 处理 `PKp2`/`Np2`，调用 ECDH 回调并派生重连密钥 |
| 7 | 重连完成 | 恒定时间校验 `MACp2`，返回 `MACs2` 并更新 `Kz` |

设置 `ServerConfig::type_numbering = TypeNumbering::Rfc9140` 后，库使用
IANA/RFC 9140 线上注册表编号：`1` 通用发现、`2` 初始参数协商、`3` 初始 ECDHE、
`4` Waiting、`5` NoobId 发现、`6` 完成 MAC、`7` 重连协商、`8` 重连 ECDHE、
`9` 重连 MAC。两种 profile 使用同一套 RFC 规范化和密码逻辑。

## RFC 9140 规范化数组

Hoob 与 MAC 输入均为固定 17 元素 JSON 数组，元素从收发 JSON 中逐字保留：

```text
[DirOrDirection, Vers, Verp, PeerId, Cryptosuites, Dirs, ServerInfo,
 Cryptosuitep, Dirp, NAI, PeerInfo, KeyingMode, PKs, Ns, PKp, Np, Noob]
```

- `Hoob = SHA256(canonicalArray)` 的最左 16 字节。
- `NoobId` 使用域分离标签 `NoobId` 与 16 字节 `Noob` 计算 SHA-256 并截断 16 字节。
- `MACp = HMAC_SHA256(Kmp, canonicalArrayWithFirstElement=1)`。
- `MACs = HMAC_SHA256(Kms, canonicalArrayWithFirstElement=2)`。
- 重连 MAC 使用 `Kmp2/Kms2`、`KeyingMode=2/3` 和 `PKs2/Ns2/PKp2/Np2`；
  不适用的 OOB 方向/Noob 位置按规范以空 JSON 字符串占位。
- KDF 采用 SHA-256 单步计数器 KDF，生成 320 字节并按 RFC 表切分
  `MSK(64) || EMSK(64) || AMSK(64) || MethodId(32) || Kms(32) || Kmp(32) || Kz(32)`。

## ECDH 回调

库不内置具体 ECDH 曲线实现；外部网关/密码模块负责 ECDH，回调返回共享密钥 `Z`：

```cpp
eap_noob::ServerConfig config;
config.realm = "eap-noob.arpa";
config.server_nonce = eap_noob::randomBytes(32);
config.ecdh = [](const eap_noob::KeyExchangeRequest& request)
    -> eap_noob::Result<eap_noob::Bytes> {
    eap_noob::Result<eap_noob::Bytes> result;
    // request.peer_public_raw_json 是收到的 PKp/PKp2 JWK 原始 JSON。
    // request.server_public_raw_json 是服务端 PKs/PKs2 原始 JSON。
    // request.peer_nonce / request.server_nonce 是解码后的 32 字节 nonce。
    result.value = external_ecdh_shared_secret(request);
    result.status = eap_noob::Status::success();
    return result;
};

eap_noob::ServerSession server(config);
eap_noob::MessageResult response = server.handleJson(peer_json);
if (response.authenticated) {
    // response.association.kz 保存持久重连密钥。
}
```

OOB 消息支持结构化 JSON 与 RFC Appendix D 风格 URL/查询串
（`P=<PeerId>&N=<Noob>&H=<Hoob>`）。结构化 OOB JSON 还要求本地方向字段
`Dir` 为 `1=peer-to-server` 或 `2=server-to-peer`；该字段不通过带内信道发送，
但参与 Hoob 摘要，因此篡改方向会导致 Hoob 校验失败。

## 安全校验原则

- JSON 解析拒绝重复键、尾随数据、非法转义、过深嵌套和超大载荷。
- 所有必填字段检查类型；Base64URL 严格解码并校验 Noob/Hoob/nonce/MAC 长度。
- 状态机只允许当前阶段的下一消息，拒绝跨阶段跳转和完成后重放。
- `Dir/Dirs/Dirp` 使用方向位语义检查，并绑定到 Hoob/MAC 规范化数组。
- `PeerId` 与会话及持久关联严格相等；`Realm/NAI` 与服务端配置和关联匹配。
- 重连时比较密码套件策略等级，低等级套件触发 `SuiteDowngrade`。
- MAC/NoobId/Hoob 比较使用恒定时间函数；MAC 失败返回 `MacVerificationFailed`。
- 公共 API 以 `Status`/`Result<T>`/`MessageResult` 报告错误，不向调用方抛出
  解析异常。

## 验证记录

- `cmake -S . -B build-default && cmake --build build-default && ctest --test-dir build-default`：通过。
- 使用 Clang 21、C++17、`-Wall -Wextra -Wpedantic`：无警告。
- AddressSanitizer + UndefinedBehaviorSanitizer 构建运行测试：通过。
