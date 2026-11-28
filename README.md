金融开放 API 网关在校验客户端提交的 HTTP Message Signatures（RFC 9421）请求签名时，需要严格按照 RFC 8941 Structured Field Values 与 RFC 9421 规范重构签名基串（Signature Base），防止攻击者利用重复组件标识、未覆盖 `@method`/`@target-uri`/`content-digest` 实施跨端点重放、篡改未签名查询参数或利用字典成员/多值头折叠规范化差异绕过验签。请在当前仓库中实现一个可导入的 TypeScript 模块（零外部依赖，仅使用 Node 内置 `node:crypto`，严格模式 `strict: true`）：

1. **RFC 8941 Structured Fields（Dictionary / Inner List / Parameters）严格解析**：自行实现解析 `Signature-Input`（字典映射到 Inner List 及签名参数 `created`、`expires`、`nonce`、`alg`、`keyid`、`tag`）与 `Signature`（字典映射到 Byte Sequence `:base64:`）的严格解码器；拒绝非法键名、重复参数、非规范 Base64 字节序列以及 `Signature-Input` 与 `Signature` 标签不匹配的情况。
2. **RFC 9421 签名基串（Signature Base）精确构建与组件防混淆**：按 `Signature-Input` 中声明的组件顺序逐项规范化并拼接行 `"<id>": <value>
`，末尾追加 `"@signature-params": <inner-list-with-params>`（不含末尾换行）；完整支持核心派生组件（`@method`、`@target-uri`、`@authority`、`@scheme`、`@request-target`、`@path`、`@query`、`@query-param;name="..."` 严格百分号编码还原与同名参数拒绝歧义）及 HTTP 字段组件（全小写字段名、多值头按 `, ` 规范合并并去除首尾 OWS、支持 `;sf` 规范化与 `;key="..."` 字典成员提取）；强制拒绝组件列表中出现重复组件标识符或引用不存在的必需头。
3. **安全策略基线、Content-Digest 绑定与防重放验签**：强制校验每条签名必须覆盖策略要求的最小安全组件集（如 `@method`、`@authority`、`@path`、`@query` 及有请求体时的 `content-digest`），防止攻击者只签 `Date` 头而任意篡改路径或载荷；当包含请求体时重算 `Content-Digest`（RFC 9530 `sha-256=:...:`/`sha-512=:...:`）与载荷字节精确比对；支持 Ed25519 / ECDSA P-256 / HMAC-SHA256 验签，校验 `created`/`expires` 时间窗及 `(keyid, nonce)` 防重放集合。

交付 TypeScript 源码与单元测试，覆盖 RFC 9421 多组件合法验签与派生组件重构、遗漏 `@path`/`content-digest` 覆盖的策略拦截、`@query-param` 篡改与同名歧义拒绝、重复组件标识符拦截、`Content-Digest` 与正文失配以及 `nonce` 重放/过期阻断等攻防场景。
