# SIP Digest 认证引擎

纯 C++17、无第三方依赖的可嵌入 SIP Digest（RFC 8760 / RFC 7616 算法族）
认证组件。提供 `WWW-Authenticate` / `Proxy-Authenticate` 挑战生成，以及
`Authorization` / `Proxy-Authorization` 凭据校验。默认策略只接受带 `qop`
的 `SHA-256` / `SHA-256-sess` 凭据。

## 快速集成

```cpp
#include "sip_digest/sip_digest.hpp"

sip_digest::InMemoryUserStore users;
users.add_user("alice", "correct-password");

sip_digest::DigestPolicy policy;  // require_qop=true, auth-int 可选
sip_digest::DigestAuthEngine engine("voip.example", users, policy);

auto challenge = engine.create_challenge();
response.set_header(challenge.header_name, challenge.header_value);

sip_digest::RequestContext request{
    "REGISTER", "sip:alice@example.com", ""};
auto result = engine.authenticate(request, authorization_value);

if (result.authenticated) {
    // result.username 是用户库中的规范用户名
} else if (result.stale) {
    // 仅当 response 正确但 nonce 已过期时成立
    auto renewed = engine.create_challenge(
        sip_digest::ChallengeHeader::WwwAuthenticate, true);
    response.set_header(renewed.header_name, renewed.header_value);
}
```

`Proxy-Authenticate` / `Proxy-Authorization` 使用同一校验入口：

```cpp
auto proxy_challenge = engine.create_challenge(
    sip_digest::ChallengeHeader::ProxyAuthenticate);
auto proxy_result = engine.authenticate(request, proxy_authorization_value);
```

生产环境应实现 `UserStore`，由账号数据库分别提供精确用户名查询和
`H(username:realm)` 索引查询；`InMemoryUserStore` 仅用于测试或小规模宿主。
`DigestAuthEngine` 内部对 nonce 状态加锁，宿主只需保证 `UserStore` 的读取安全。

## 公开接口

- `DigestPolicy`：`require_qop`、`require_auth_int`、算法/`userhash` 开关、
  nonce 生命周期与过期保留窗口、最大使用次数、nonce 记录上限。
- `create_challenge(header, stale)`：签发绑定 `realm`、`opaque`、到期时间、
  最大使用次数的随机 nonce，并生成完整挑战头。
- `authenticate(request, authorization)`：校验算法、`qop`、URI/方法绑定、
  `userhash`、账号锁定、nonce 生命周期、`nc` 单调性和摘要。
- `sha256_hex` / `digest_response`：标准 SHA-256 与客户端摘要计算辅助函数。
- `normalize_sip_uri`：SIP URI 比较所需的 scheme/host 大小写、百分号编码、
  默认端口规范化。

## 安全边界

- 永不接受 `MD5` / `MD5-sess`；缺少 `algorithm` 按旧式降级拒绝，最终响应
  强制使用 64 个十六进制字符的 SHA-256 摘要。
- 默认要求 `qop`；`require_auth_int=true` 时 `qop=auth` 被直接拒绝。
  `auth-int` 的 `A2` 使用实际请求体 `H(entity-body)`，正文篡改会导致失败。
- nonce 记录包含绑定 `realm`、签发到期上限、`opaque` 和最大成功使用次数。
  到期上限不会因使用而延长。记录仅在 `stale_grace` 后清理，以保留过期语义。
- 同一 nonce 的 `nc` 严格单调递增；零值、非 8 位十六进制、重复或回退
  `nc` 均拒绝。跨 `realm`/`opaque` 的 nonce 混用拒绝。
- 凭据中的 `uri` 与 SIP Request-URI 规范化后比较；摘要中的 `A2` 使用实际
  请求方法，阻止 `REGISTER` 凭据重放为 `INVITE`/`BYE`。
- `userhash=true` 时只通过用户哈希索引查找，并再次校验
  `username == H(canonical-username:realm)`；不会回退为明文用户名查询。
  锁定状态在哈希用户路径上同样生效。
- `stale` 只在摘要密码学校验成功且已知 nonce 已过期时返回。错误密码、
  错误正文、错误 `opaque`、未知/伪造 nonce 一律不置位 `stale`。
- `response`、`opaque` 与 `userhash` 映射比较使用固定长度循环的常量时间
  比较，不依赖提前退出的字符串相等。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试覆盖 SHA-256 标准向量、`SHA-256-sess`、`auth-int` 正文篡改、`userhash`
与锁定账号、`nc` 重放/格式、算法与保护级别降级、URI/方法重放、跨 realm/
opaque 混用及 `stale` 侧信道隔离。工程使用 `-Wall -Wextra -Wpedantic -Werror`
构建。
