电信 VoIP 边界会话控制器（SBC）在接入跨运营商 SIP INVITE 呼叫时，需要拦截伪造主叫号码的骚扰与诈骗呼叫。请为 Go 语言编写的 SIP 信令代理实现一个可导入的 STIR/SHAKEN 验证包，仅使用 Go 标准库（`crypto/ecdsa`、`crypto/x509`、`encoding/asn1`、`encoding/base64`、`encoding/json` 等），严格按 RFC 8224、RFC 8225 与 RFC 8226 完成 `Identity` 头解析、PASSporT 验签、号码权属核验与防降级裁决。

SIP Identity 头与 PASSporT 结构校验：精确解析 `Identity` 头的值，支持完整 JWS 与 Compact Form（仅 `header..signature` 省略 payload 时按规范从 SIP `From`/`To`/`Date` 重建规范化 JSON payload），提取分号分隔参数 `info=<https-uri>`、`alg` 与 `ppt`。严格校验 JWS Protected Header 中 `alg` 必须为 `"ES256"`（拒绝 `none`、HS256 或其他弱算法降级）、`typ` 必须为 `"passport"`、`ppt` 必须为 `"shaken"` 且与头部参数一致、`x5u` 必须与 `info` 参数精确匹配且采用受信任 HTTPS 域名白名单。解码 Claims 提取 `attest`（仅允许 `"A"`、`"B"`、`"C"`）、`orig.tn`、`dest.tn` 数组、`iat` 整数时间戳与 `origid` UUID，拒绝未知重复键、科学计数法伪造 `iat` 或多余嵌套结构导致的解析歧义。

电话号码规范化、证书 TNAuthList 校验与防篡改不变量：对 SIP 报文传入的 `From`、`To` URI 中的号码与 PASSporT 内的 `orig.tn`/`dest.tn` 执行 RFC 8224 E.164 规范化（剥离视觉分隔符与前导 `+`，校验纯数字长度 1–15 位），要求 `orig.tn` 与主叫精确一致且被叫号码必须命中 `dest.tn` 集合，防止攻击者截取合法 PASSporT 篡改目标被叫实施跨呼叫嫁接。证书链由调用方通过 `x5u` 缓存注入，包内不仅须校验证书链至受信任 STI-PA 根证书、核对有效期与 EKU，还必须通过 `encoding/asn1` 解析 RFC 8226 定义的 `TNAuthList` X.509 扩展（OID `1.3.6.1.5.5.7.1.26`），核验签发证书被授权的 `SPC`、`TNRange` 或单个 `TN` 确实覆盖当前主叫 `orig.tn`，否则判为越权签发。ES256 签名按 RFC 7515 规范解析 64 字节固定长度 `R || S` 大端整数并调用标准库 ECDSA P-256 验签。

时效性、防重放与认证等级防降级：校验 `iat` 与当前时间以及 SIP `Date` 头偏差均不超过配置的鲜活窗（默认 ±60 秒）；维护带过期淘汰的 `(origid, orig.tn, iat)` 重放缓存，拒绝短时间内重复投递同一 PASSporT 的截断重放呼叫。同时支持主叫号段策略表：对已登记为强制 Full Attestation（`"A"` 级）的运营商号段，若收到 `"B"`、`"C"` 级或无 `Identity` 头的呼叫，直接判为认证等级降级并拒绝放行。

在包内编写完整的 `go test` 单元测试，覆盖完整与 Compact Form PASSporT 签验、ES256 篡改与 `alg=none` 降级拒收、ASN.1 `TNAuthList` 范围授权与越权拦截、被叫篡改嫁接阻断、时间窗过期与 `origid` 重放拦截以及 `"A"` 级号段降级拒收。
