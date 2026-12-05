# gnap-cpp — 可嵌入的 RFC 9635 (GNAP) 协议核心库

面向下一代授权服务器（AS）协议核心调用的 C++17 认证库，零外部依赖。
SHA-256 / HMAC-SHA-256 / Base64URL / 常量时间比较 / 操作系统 CSPRNG /
最小 JSON 编解码全部内置；非对称签名校验通过回调由宿主注入（JWS、
RFC 9421 HTTP 消息签名、mTLS 等均可接入）。

库以“纯 C++ 类型 + 传输无关引擎”提供：HTTP 层把请求映射为
`gnap::GrantRequest` / `gnap::ContinueRequest` / `gnap::ManageRequest`，
引擎返回 `Result<T>` 与稳定错误码及安全异常日志；`gnap/codec.hpp` 提供
RFC 9635 JSON 报文映射。

## 需求覆盖

- **密钥绑定证明（回调注入）**：`GnapAuthorizationServer` 构造时接收
  `KeyProofVerifier`；`createGrant` 在创建会话前调用回调校验客户端公钥证明，
  失败即拒绝并记录 `invalid_key_proof`，且不产生授权实例。后续 continue /
  令牌管理 / 资源访问再次校验并比对绑定指纹，密钥不匹配返回 `KeyMismatch`
  并标记 `key_mismatch`。
- **续期令牌单次消费轮换**：`continue.access_token` 与 `continue.uri` 按授权
  实例一一对应；每次被接受的 `continueGrant`（含 pending 轮询）消费当前代
  令牌并签发下一代。重放已消费令牌 → `ContinueTokenReplayed`；A 实例令牌用于
  B 实例端点 → `ContinueTokenCrossGrant`；未知令牌 / 端点不匹配分别拒绝。
  攻击均写入 `anomalies()`。校验失败（密钥错误、ref 错误）不消费当前令牌。
- **重定向交互防固定校验**：按 RFC 9635 §4.2.3，将
  `客户端随机数 \n 服务端交互随机数 \n interact_ref \n 授权端点 URL`
  （单 LF 分隔、无尾换行）计算 SHA-256 并输出无填充 Base64URL；
  `verifyInteractionHash` 对 32 字节摘要做常量时间比较，兼容带填充编码。
  任意分量篡改、哈希伪造、回调 ref 调换均被拒绝。
- **多具名令牌生命周期**：一次授权可下发多个具名令牌，各自为 key-bound
  （绑定密钥指纹与 `key` 证明）或 bearer（带 `bearer` 标志），并携带独立
  `manage.uri` 与 `manage.access_token` 句柄。`rotateToken` / `revokeToken`
  精准作用于单个令牌：旧值立即失效（`TokenRotated`），撤销后换票返回
  `TokenRevoked` 并标记 `token_rotate_after_revoke`；同组其他令牌不受影响。
- **严格状态机**：`processing → pending → approved → finalized` 由
  `canTransition` 强制；`finalized` 为终态，之后续期、令牌管理、资源校验
  全部拒绝并记录异常；交互被拒绝也进入终态。
- **测试**：`gnap_tests` 共 55 个用例，覆盖续期重放、跨实例混用、交互哈希
  伪造与分量篡改、子令牌隔离轮换、精准撤销、密钥不匹配、状态迁移、JSON
  编解码与端到端流程；`gnap_demo` 为可执行完整演示并注册为 CTest。

## 目录结构

- `include/gnap/gnap.hpp`：伞头文件，一次包含全部公共 API。
- `include/gnap/sha256.hpp` + `src/sha256.cpp`：SHA-256、HMAC、Base64URL、
  常量时间比较、CSPRNG。
- `include/gnap/json.hpp` + `src/json.cpp`：有序 JSON DOM、解析/序列化、
  query 编解码。
- `include/gnap/errors.hpp`：`ErrorCode`、`Status`、`Result<T>`、异常码。
- `include/gnap/types.hpp` + `src/types.cpp`：领域类型与状态迁移表。
- `include/gnap/interaction.hpp` + `src/interaction.cpp`：交互哈希与回调 URL。
- `include/gnap/gnap_server.hpp` + `src/gnap_server.cpp`：AS 协议核心引擎。
- `include/gnap/codec.hpp` + `src/codec.cpp`：GNAP JSON 报文映射。
- `tests/`：注册式迷你测试框架与 8 个测试文件（55 用例）。
- `examples/demo.cpp`：端到端演示。
- `CMakeLists.txt`：静态库 `gnap` + `gnap_tests` + `gnap_demo` + CTest。

## 构建与测试

需要 C++17 工具链与 CMake ≥ 3.16；无第三方依赖、无网络需求。

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/gnap_tests   # 也可直接运行
./build/gnap_demo
```

仅构建库：`cmake -S . -B build -DGNAP_BUILD_TESTS=OFF`。

Apple 平台的 CMake 已自动把 `/Library/Developer/CommandLineTools/usr/bin`
前置到 `PATH`，规避未激活的 `/usr/bin/ar`、`/usr/bin/ranlib` xcode-select
垫片；普通开发机上该路径不存在或工具等价，不受影响。

测试中的 SHA-256 / HMAC / 交互哈希向量由系统 OpenSSL 独立计算交叉核对；
测试另在 AddressSanitizer + UndefinedBehaviorSanitizer 下全部通过。

## 快速上手

```cpp
#include "gnap/gnap.hpp"
using namespace gnap;

KeyProofVerifier verifier = [](const KeyProofRequest& req) -> KeyProofVerdict {
    // 用宿主公钥验证 req.signature over req.message（JWS / RFC 9421 / mTLS）
    return {true, "fp-of-bound-key", "ok"};
};
GnapAuthorizationServer as(verifier);

GrantRequest req;
req.grant_endpoint = "https://as.example.com/gnap";
req.client_key = {"kid-1", "jws", /* jwk json */ "{}"};
req.key_proof = {"kid-1", "jws", canonical_message, signature};
req.tokens = {
    {"payments", {"pay:read", "pay:write"}, false, 3600},
    {"metrics",  {"metrics:read"}, true,  3600},
};
req.interaction = {"redirect", "https://client.example.com/finish",
                   "client-nonce", "sha-256"};

auto created = as.createGrant(req);
auto cb = as.completeInteraction(created->grant_id, true);
bool hash_ok = verifyInteractionHash(
    {req.interaction.client_nonce, cb->server_nonce,
     cb->interact_ref, req.grant_endpoint}, cb->hash);

ContinueRequest cont{created->continue_credential.uri,
                     created->continue_credential.token,
                     cb->interact_ref, client_key_proof};
auto approved = as.continueGrant(cont);  // Approved + TokenView 列表

ManageRequest rot{approved->tokens[0].manage_uri,
                  approved->tokens[0].manage_handle, key_proof};
auto fresh = as.rotateToken(rot);       // 仅该令牌轮换，兄弟不受影响
as.revokeToken({/* 另一令牌的 manage uri/handle/proof */});

for (const Anomaly& a : as.anomalies()) { /* 审计 */ }
```

JSON 映射入口：`codec::parseGrantBody`、`codec::grantRequestToWireJson`、
`codec::grantCreatedToJson`、`codec::continueResponseToJson`、
`codec::errorBodyToJson`。

## 关键不变量

- 续期令牌在被接受的 continue 请求后立即失效；旧代重放记
  `continue_token_replay`，跨实例混用记 `continue_token_cross_grant`。
- 交互哈希比较走 32 字节摘要的常量时间路径；任一输入分量变化都会失配。
- key-bound 令牌的管理与使用必须通过注入回调且指纹与绑定一致；bearer
  令牌仅依赖令牌值 / manage 句柄保密性。
- `Finalized` 不可逆，终态后无可用续期或管理凭据。
- 引擎内部加锁，可在多线程 HTTP 核心中共享一个实例；注入回调应避免重入
  调用同一服务器。

## 许可

MIT
