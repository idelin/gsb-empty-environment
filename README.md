多集群服务网格与零信任工作负载身份网关在验证跨集群调用方的 SPIFFE X.509-SVID 与 JWT-SVID 时，需要严格遵循 SPIFFE 规范校验工作负载 ID（`spiffe://<trust-domain>/<path>`）、联邦信任包（Trust Bundle）隔离边界以及证书/令牌的防冒充约束，防止被攻陷的外部联邦信任域签发冒充本域工作负载的 SVID，或利用大小写、百分号编码、`..` 路径段与多 URI SAN 混淆绕过授权策略。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用 Go 标准库）：

1. **SPIFFE ID 严格语法与防混淆规范化校验**：严格按 SPIFFE ID 规范解析与验证 `spiffe://<trust-domain>/<path>`：拒绝非 `spiffe` 协议、拒绝含用户信息（`@`）、端口号（`:`）、查询串（`?`）、片段（`#`）、百分号编码（`%`）、空段（`//`）、尾部斜杠、相对段（`.`/`..`）及非法字符；强制要求 `<trust-domain>` 仅由小写字母、数字、`-`/`_`/`.` 组成且长度 1–255 字节，总长 <= 2048 字节。
2. **X.509-SVID 严格合规性与跨信任域防冒充验证**：校验 X.509-SVID 叶证书必须有且仅有 **1 个** URI SAN 且为合法 SPIFFE ID（拒绝多个 URI SAN 企图混淆身份）、叶证书 `BasicConstraints` 不得为 `cA=TRUE`、不得包含 `keyCertSign`/`cRLSign`、必须包含 `digitalSignature`；根据叶证书 SPIFFE ID 提取声明的 `<trust-domain>`，严格仅从该 `<trust-domain>` 对应的专属联邦 Trust Bundle 根证书池验证签名链（绝不允许把多个信任域的根证书混入同一根池，从而彻底阻断信任域 B 的 CA 签发 `spiffe://domain-a/admin` 冒充信任域 A 工作负载的跨信任域伪造攻击）。
3. **JWT-SVID（JWKS Bundle）严格校验与受众/算法防混淆**：解析紧凑 JWS 形式的 JWT-SVID（支持 `ES256`/`RS256`/`PS256`/`EdDSA`，强制拒绝 `none` 及对称 `HS*` 算法），从 `sub` 提取合法 SPIFFE ID 并定位对应 `<trust-domain>` 的 JWKS Bundle 按 `kid` 验签；强制核验 `exp`（必填且未过期）、`aud`（必填且包含本服务期望受众，支持字符串数组严格匹配），拒绝缺少 `sub`/`aud`/`exp` 或签名密钥归属错误信任域的令牌。

交付 Go 包源码与 `go test` 单元测试，覆盖合法本域与跨联邦域 X.509-SVID / JWT-SVID 验证、恶意联邦域 CA 冒充本域 ID 阻断、多 URI SAN 拒绝、包含 `..`/`%2f`/端口/大写信任域的 SPIFFE ID 拒绝、叶证书 `cA=TRUE` 拒绝以及 JWT-SVID `alg=none`/受众失配/跨域密钥验签阻断等攻防用例。
