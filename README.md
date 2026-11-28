多跳微服务网格的授权服务器在实现 OAuth 2.0 Token Exchange（RFC 8693）时，需要防止被攻陷的中间服务在令牌交换过程中实施权限放大（Scope Escalation）、延长原始用户令牌过期时间（TTL Extension）、伪造或截断嵌套 `act`（Actor）委派链隐藏中间调用者、或绕过受众（Audience）边界换取无关高危服务的访问令牌。请在当前仓库中实现一个可导入的 TypeScript 模块（零外部依赖，仅使用 Node 内置 `node:crypto`，严格模式 `strict: true`）：

1. **RFC 8693 令牌交换请求解析与双重令牌密码学验签**：验证 `grant_type == "urn:ietf:params:oauth:grant-type:token-exchange"`，解析并校验 `subject_token`（必填）与可选 `actor_token` 及其类型 URI（`access_token`、`id_token`、`jwt`）；使用独立验签器核验两个 JWT 的签名（支持 ES256/RS256，严禁 `none` 与对称算法混淆）、`iss`、`exp`/`nbf` 及 `aud`（`subject_token` 的受众必须包含当前发起交换的客户端服务，杜绝跨服务偷渡他人令牌进行交换）。
2. **单调权限缩窄与有效期防延长不变量引擎**：依据可配置的委派信任策略图（哪些 Actor 服务有权代理交换发往哪些目标 `audience`/`resource` 的令牌及允许的最大委派深度 `max_depth`），强制执行以下硬性安全不变量：(a) 签发的新令牌 `scope` 必须是 `subject_token.scope ∩ requested_scope ∩ policy_allowed_scope` 的严格子集，绝不允许凭空新增任何权限位；(b) 新令牌 `exp` 严格不得晚于 `min(subject_token.exp, actor_token.exp, now + max_ttl)`，阻断无限续期；(c) 区分 Delegation（委派，保留原 `sub` 并嵌套 `act`）与 Impersonation（严格默认禁止，除非策略显式授权且受限）；(d) 严格验证 `resource`/`audience` URI 规范化（拒绝含片段、相对路径或未注册受众）。
3. **嵌套 `act` 声明防伪造与循环委派阻断**：在 Delegation 模式下，将原 `subject_token` 中已有的 `act` 对象完整保留为新 `act.act` 子节点，新外层 `act.sub` 强制设为经认证的调用方身份（绝不采信请求体自报身份）；检测并阻断委派链中出现同一 Actor 环路（Cycle）或嵌套深度超过 `max_depth` 的放大攻击，最后签发新的标准 JWT。

交付 TypeScript 源码与单元测试，覆盖多跳合法 Delegation 令牌交换、请求未授权限导致 Scope 放大拦截、试图延长 `exp` 阻断、中间服务伪造/截断 `act` 链、委派环路与深度超限拦截以及跨服务偷渡 `subject_token` 阻断等场景。
