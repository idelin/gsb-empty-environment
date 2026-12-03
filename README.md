零信任 API 授权服务器（AS）采用 GNAP（RFC 9635）取代传统重定向授权，客户端凭继续句柄推进授权状态机，并以 RFC 9421 HTTP 消息签名证明绑定密钥持有权。攻击者常在交互回调中伪造 `interact_ref` 实施会话固定、持截获的 `continue.access_token` 更换签名密钥或漏签 `content-digest` 篡改请求体、重放同 `nonce` 签名请求，或在令牌轮换后重放旧令牌。为该授权宿主实现仅用 Go 标准库的可导入 `gnap` 状态机与密钥绑定核验包，非对称验签通过调用方回调注入。

核心状态机与安全机制：
1. **授权生命周期与交互完成哈希**：实现 `PendingInteraction -> Approved -> Finalized / Revoked` 状态机，禁止非法跳转或操作终态授权。携 `interact_ref` 继续时，按 RFC 9635 第 4.2.3 节计算 `Base64URL(SHA-256(client_nonce + "\n" + server_nonce + "\n" + interact_ref + "\n" + grant_endpoint_uri))` 并常量时间比对，校验后立即作废 `interact_ref`。
2. **继续句柄与 RFC 9421 签名绑定**：核验 `Authorization: GNAP <token>` 命中有效继续/管理令牌；解析 `Signature-Input` 与 `Signature` 重构签名基串，强制覆盖 `@method`、`@target-uri`、`authorization`，请求体非空时必覆 `content-digest` 且 `sha-256=:...:` 匹配原始请求体；校验 `keyid` 匹配绑定 JWK，拒绝 `alg=none`。
3. **时间窗与 `(keyid, nonce)` 防重放**：校验 `created` 落在时钟偏移窗口内；有界重放表记录 `(keyid, nonce)` 与签名摘要，重复提交报 `SignatureReplay`。
4. **令牌轮换与复用即全族吊销**：实现 Rotate/Revoke；轮换即作废旧令牌，若历史旧令牌被再次呈递，立刻吊销整条 Grant 及全部活跃令牌并返回 `TokenReuseDetected`。

附带 `go.mod` 与 `testing` 单测，覆盖授权创建/交互/继续/轮换/撤销全链路、错误 `interact_ref` 哈希、非绑定密钥、漏签 `content-digest`、签名重放与旧令牌复用触发整族吊销。
