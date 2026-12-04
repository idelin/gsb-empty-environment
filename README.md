# acme-core — 纯 C++17 RFC 8555 ACME 认证网关状态机库

面向自动化证书签发服务（CA）认证网关的**零第三方依赖** C++17 库。它把 RFC 8555（ACME）中最容易出错的鉴权裁决、一次性 Nonce、JWS 保护头策略、账户密钥轮换与订单/授权/挑战状态机收敛为一个可嵌入静态库；密码学操作（JWS 验签、JWK 指纹、挑战外证、证书签发）全部通过**注入回调**完成，库本身不链接任何加密实现。

## 能力清单（与需求逐项对应）

- **一次性 Replay-Nonce 池**（`include/acme/nonce_pool.hpp`）
  - `issue()` 签发 128-bit 随机 base64url Nonce 并记录过期时间；
  - `consume()` 仅允许消费一次：有效未过期立即销毁；重复使用 -> `NonceReplay`；过期 -> `NonceExpired`；从未签发/伪造 -> `NonceUnknown`（保留短期墓碑以区分重放）；
  - TTL、容量上限、过期清理、内部互斥；时钟与随机源均可注入；
  - 网关对**每个**请求在响应侧 `Replay-Nonce` 头签发新值（错误响应也不例外）。
- **JWS 受保护头强制策略**（`include/acme/jws.hpp`、`src/jws.cpp`）
  - 紧凑 JWS 解析并原样重建签名输入 `b64(protected) + "." + b64(payload)`；
  - `alg` 必须命中非对称白名单 `RS256/384/512、PS256/384/512、ES256/384/512、EdDSA`，显式阻断 `alg=none`、`HS*` 对称算法混淆及一切未知算法；
  - `kid` 与 `jwk` **互斥且必居其一**；`jwk` 仅允许出现在 new-account；
  - 保护头 `url` 与实际接入端点做 `std::string` **字节级精确比较**（含 query）；
  - POST-as-GET 空载荷约束：读资源路由载荷必须为空，动作路由载荷必须为 JSON 对象；
  - 验签调用注入的 `JwsVerifier`，RFC 7638 指纹调用注入的 `JwkThumbprinter`。
- **keyChange 双层嵌套 JWS 轮换**（`src/gateway.cpp` 的 `handleKeyChange`、`src/account_store.cpp`）
  - 外层：`kid` 为当前账户 URL，用**当前账户公钥**验签；
  - 内层：外层 payload 即扁平化内层 JWS；内层保护头携带**新公钥 `jwk`**，且其 `url` 与同一 key-change 端点字节一致，用新 `jwk` 自签验签；
  - 内层载荷 `account` 必须与当前 kid 精确相等；`oldKey` 的注入指纹必须与当前账户指纹恒定时间比较一致；
  - 全部校验通过后在网关互斥区内**单次提交**替换 JWK/指纹并 `keyVersion++`；验证路径只认当前密钥、不保留旧钥回退，旧钥签名的重放/回滚请求一律 `SignatureInvalid`；失败轮换不改变账户（无裂脑）。
- **订单 / 授权 / 挑战状态机**（`include/acme/state_machine.hpp`、`src/order_manager.cpp`）
  - 订单五态严格转换：`pending -> ready -> processing -> valid/invalid`，`ready -> processing`，`processing -> valid/invalid`，`valid/invalid` 为终态；
  - 授权 `pending/valid/invalid/expired/deactivated`、挑战 `pending -> processing -> valid/invalid` 均有显式转换表；
  - 支持 `http-01`、`dns-01`、`tls-alpn-01`，统一核验 `keyAuthorization = token + "." + <当前账户 JWK 指纹>` 绑定（分隔符唯一性 + 恒定时间比较）；类型相关外证（HTTP 抓取 / DNS TXT / TLS-ALPN 握手）由 `ChallengeProofChecker` 注入，库对观测到的绑定串再独立复核；
  - finalize 闸门：账户归属、CSR、订单未过期、状态必须 `ready` 且全部授权 `valid` 未过期，否则分别返回 `OrderNotReady / OrderExpired / OrderInvalid / AccountMismatch`；签发回调驱动 `processing -> valid`（失败 -> `invalid`）。
- **可嵌入接口**：`acme::Gateway` 提供 `process(HttpRequest) -> HttpResponse` 全链路入口，以及 `registerAccount / createOrder / submitChallengeProof / runChallengeValidation / finalizeOrder / certificate / issueNonce / noncePool` 等高层方法；资源 JSON 序列化与 RFC3339 时间工具公开。
- **单元测试**：自带零依赖测试框架，`tests/` 共 37 个用例、2290 项断言，重点覆盖双层轮换篡改（外层签名、内层签名、account 声明、oldKey 指纹、内层 url、错误外层密钥、Nonce 重放、旧钥回滚）、Nonce 重放/伪造/过期、越态签发、过期阻断、三类挑战绑定、JWS 头策略与 POST-as-GET。测试内置自包含 SHA-256/HMAC 测试密码替身（仅测试用，库本身不含密码学）。

## 目录结构

```
include/acme/   公共头：gateway / jws / nonce_pool / state_machine /
                order_manager / account_store / callbacks / types /
                json / codec / clock / result / error
src/            库实现，编译为静态库 acme_core
tests/          单元测试 acme_tests（CTest 用例名 acme_unit_tests）
examples/       basic_usage.cpp 可编译嵌入示例（含最小 SHA-256 指纹回调）
CMakeLists.txt  C++17 + 静态库 + 测试 + 示例
```

## 构建与测试

需要 C++17 编译器与 CMake >= 3.16，无第三方依赖。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/acme_tests
./build/acme_example
```

macOS 说明：若镜像中 `/usr/bin/ar` 是失效的 xcode-select 垫片（无完整 Xcode），`CMakeLists.txt` 会在 `project()` 前自动改用 `/Library/Developer/CommandLineTools/usr/bin/ar|ranlib`；Linux 不受影响。已在 Apple clang 21 (arm64) 下完成 Release 构建、`-Wall -Wextra -Wpedantic` 零警告、CTest 全绿，并通过 AddressSanitizer + UndefinedBehaviorSanitizer。

## 嵌入方式

```cpp
#include "acme/gateway.hpp"

acme::GatewayConfig cfg;
cfg.baseUrl = "https://ca.example.com/acme";
cfg.clock   = std::make_shared<acme::SystemClock>(); // 可选，默认系统时钟
cfg.verifyJws = [](const acme::JwsVerifyInput& in) -> bool {
    // 用 OpenSSL / Security.framework 等按 in.alg 验签；
    // in.signingInput 为精确签名输入，in.signature 为原始签名字节，
    // in.jwk 为已解析验签公钥（newAccount 用头内 jwk，其余用账户当前 jwk）。
    return myCryptoVerify(in);
};
cfg.thumbprint = [](const acme::Json& jwk) -> std::string {
    // RFC 7638：base64url(SHA-256(canonical JSON，成员按 key 排序、无空白))
    return myRfc7638Thumbprint(jwk);
};
cfg.checkProof = [](const acme::Challenge& ch, const std::string& expectedKeyAuth) {
    // 按 ch.type 执行 http-01 / dns-01 / tls-alpn-01 外证，
    // 返回 ok 与实际观测到的 keyAuthorization（库会再做绑定裁决）。
    return myProver(ch, expectedKeyAuth);
};
cfg.issueCert = [](const acme::Order& order, const std::string& csr)
    -> acme::Result<std::string> { return myCaIssue(csr); };

acme::Gateway gateway(cfg);

acme::HttpRequest req;
req.method = "POST";
req.url    = "https://ca.example.com/acme/new-order"; // 必须与 JWS protected url 逐字节一致
req.body   = rawCompactJwsBody;
acme::HttpResponse resp = gateway.process(req);
// resp.status；resp.header("Replay-Nonce")；
// 成功时 resp.body 为资源 JSON，失败时为 application/problem+json，
// resp.errorCode 为细粒度裁决码（acme::Err）。
```

URL 路由约定（`Gateway::routeRequest` 按路径段识别，兼容 `/acme/...` 前缀）：

| 端点 | 路由 | 鉴权 | 载荷约束 |
| --- | --- | --- | --- |
| `GET/HEAD /new-nonce` | NewNonce | 无 | 签发 Nonce，返回 204 |
| `POST /new-account` | NewAccount | 头内 `jwk` + 验签 | 非空 JSON |
| `POST /new-order` | NewOrder | `kid` 账户 + 验签 | 非空 JSON（`identifiers`） |
| `POST /key-change` | KeyChange | 外层 `kid` 当前钥 + 双层 JWS | 外层载荷为内层扁平 JWS |
| `POST /order/<id>/finalize` | FinalizeOrder | `kid` + 归属校验 | 非空 JSON（`csr`） |
| `POST /order/<id>` | GetOrder | `kid` + 归属 | 空载荷 POST-as-GET |
| `POST /authz/<id>`、`/challenge/<id>`、`/cert/<id>`、`/acct/<id>` | 只读 | `kid` + 归属 | 读为空；challenge 可取 `{}` |
| `POST /challenge/<id>` | Challenge | `kid` + 归属 | `{}` 或对象，驱动挑战 |
| `POST /revoke-cert` | RevokeCert | `kid` | 非空 JSON |

不经过 HTTP 解析时可直接使用高层 API：`registerAccount`、`getAccount`、`createOrder`、`getOrder/getAuthz/getChallenge`、`verifyChallengeBinding`、`submitChallengeProof`、`runChallengeValidation`、`finalizeOrder`、`completeIssuance/failIssuance`、`certificate`、`issueNonce`、`noncePool`。

## 设计说明

- 库不使用异常做控制流（`Result<T>` / `Status` + `Err` 枚举）；`Gateway::process` 兜底捕获注入回调抛出的异常并映射为 5xx/401。
- `Gateway` 内部互斥串行化状态变更，KeyChange 提交点唯一，保证原子切换与无旧钥回滚。
- 时间经 `acme::Clock` 注入（测试用 `FakeClock`），随机字节经 `RandomBytes` 注入（默认回退为带随机设备/时间/地址熵的 splitmix；生产应注入 CSPRNG）。
- 验签与指纹是唯一密码学边界：库只做协议裁决与状态机，真实算法强度由注入后端保证。
