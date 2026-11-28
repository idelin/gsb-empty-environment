新一代开放金融授权服务器（AS）在落地 IETF GNAP（RFC 9635 Grant Negotiation and Authorization Protocol）替代传统 OAuth 2.0 时，需要一套严格的状态机与密码学绑定验证包，防御攻击者利用前端回调拦截实施会话固定（Session Fixation / Mix-Up Attack）、篡改或重放 `interact_ref`、使用非原客户端密钥冒充发起 `continue` 续传请求、或在续传阶段偷换更宽的 `access_token` 权限范围。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用 Go 标准库）：

1. **GNAP 初始授权请求与客户端密钥证明（Key Proof）强绑定**：解析授权请求（`access_token` 权限描述列表、`client.key` 支持 JWK 公钥与 `proof` 类型 `jws`/`httpsig`、`interact.start`/`finish` 参数），校验 `interact.finish` 中的 `method == "redirect"`、`uri` 必须为合法 HTTPS（拒绝 `javascript:`/`http:`/含片段 `#`）、`nonce`（客户端随机值，要求 >= 16 字节熵值）与 `hash_method`（仅允许 `sha-256`/`sha-384`/`sha-512`，拒绝弱哈希）；验证请求携带的 JWS Detached Proof（覆盖请求方法、目标 URI、请求体摘要与时间戳）与声明的 `client.key` 完全匹配，签发唯一 `grant_id`、`as_nonce` 与 `continue_access_token`。
2. **RFC 9635 第 4.2.3 节 `interact` 哈希精确计算与防 Mix-Up/会话固定校验**：当最终用户完成交互后，AS 生成一次性 `interact_ref` 并严格按 RFC 9635 规范计算回调绑定哈希：`hash = Base64URL(Hash(client_nonce + "
" + as_nonce + "
" + interact_ref + "
" + grant_endpoint_uri))`（精确以单个 LF `
` 分隔四个字段且末尾无换行）；客户端在收到回调时调用本包核验 `hash` 与 `interact_ref`，拦截任何试图将攻击者 `interact_ref` 注入受害者回调的会话固定与 Mix-Up 攻击。
3. **`continue` 续传阶段三重防御与单调状态机**：处理客户端携带 `interact_ref` 发起的 `continue` 请求，强制同时校验：(a) `Authorization: GNAP <continue_access_token>` 恒定时间匹配；(b) 请求的密码学 Key Proof 必须由**初始请求绑定的同一客户端公钥**签名（拒绝中途更换公钥）；(c) `interact_ref` 匹配当前 Grant、未过期且**仅限单次消费**（二次重放立即吊销整个 Grant）；(d) 严格执行 Grant 状态机（`pending -> approved -> finalized/revoked`），拒绝在 `pending` 或 `revoked` 状态下签发访问令牌，且最终签发的令牌权限严格为初始请求授权集的子集。

交付 Go 包源码与 `go test` 单元测试，覆盖完整 GNAP 请求→交互哈希校验→`continue` 续传签发闭环、篡改 `grant_endpoint_uri`/`client_nonce` 触发 `interact` 哈希失败、更换客户端密钥发起 `continue` 阻断、`interact_ref` 二次重放触发 Grant 吊销、弱哈希算法拒绝以及非法回调 URI 拦截等攻防场景。
