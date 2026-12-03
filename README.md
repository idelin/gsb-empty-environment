工业物联网与边缘基础设施在执行零接触设备入网引导时，遵循 BRSKI（RFC 8995）与制造商凭证规范（Voucher，RFC 8366）：新设备（Pledge）凭出厂 `IDevID` 证书向域注册器（Registrar）发起引导，注册器转请制造商授权服务（MASA）签发绑定该域根证书的 Voucher。攻击者常劫持局域网充当伪造 Registrar 诱骗设备信任恶意域锚点、重放他机历史 Voucher、用无 `nonce` 离线凭证冒充实时凭证绕过新鲜度检查，或篡改 `assertion` 级别伪造所有权核验。为该 Go 引导认证宿主编写零外部依赖、仅用标准库的可导入 `brski` 凭证核验包，外层签名通过调用方回调校验。

核心格式与安全不变量：
1. **严格 Voucher（RFC 8366）解析**：解析 `ietf-voucher:voucher` JSON（拒绝未知关键字段、重复键与尾随垃圾），提取 `created-on`、`expires-on`（RFC 3339）、`assertion`（仅允许 `verified`/`logged`/`proximity`）、`serial-number`、`idevid-issuer`、`pinned-domain-cert`（Base64 DER X.509）、`domain-cert-revocation-checks` 与 `nonce`（不少于 16 字节）。
2. **`IDevID` 绑定与伪造域锚点阻断**：核验 Voucher 外层签名命中预置 MASA 信任锚；强制 `serial-number` 与 Pledge `IDevID` 序列号一致（`idevid-issuer` 存在时匹配签发者标识）；用标准库 `crypto/x509` 解析 `pinned-domain-cert`，确认当前 Registrar TLS 证书链归属该域锚点，阻断伪造注册器。
3. **`nonce` 新鲜度与离线降级拦截**：实时引导策略下强制携带 `nonce` 且常量时间匹配本次 Pledge 随机值（单次消费作废），拒绝 `nonce-less` 离线降级；核验 `created-on <= now < expires-on` 且禁止同时缺少 `nonce` 与 `expires-on`；校验 `assertion` 满足最低保证级别。

提供 `go.mod`、Go 包源码与 `testing` 单测，覆盖实时与离线引导、`serial-number` 失配、`pinned-domain-cert` 域锚点不符、`nonce` 重放与 `nonce-less` 降级、过期凭证及 `assertion` 级别不足拒收。
