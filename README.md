直流快充桩（EVSE）充电控制器执行 ISO 15118-20 即插即充（Plug & Charge）无感鉴权时，车端需提交合约证书链与会话签名以证明计费归属。多级移动出行运营商（MO）共享网络下，攻击者可能利用越权子 CA 签发其他运营商前缀的 EMAID 证书、混入非规范 DER 长度制造双视图、将非 CA 叶证书冒充中间人，或重放历史 `AuthorizationReq` 盗刷充电额度。面向该充电控制宿主开发零外部依赖的 C++17 合约鉴权组件，哈希与非对称验签通过调用方回调注入。

核心解析与安全防线：
1. **严格 ASN.1 DER X.509v3 证书链解码**：逐字节校验 DER 标签与定长编码，拒绝不定长、非最短长度、非最小补码 `INTEGER` 与非法 `BIT STRING` 填充；完整解析 `V2G Root CA -> MO Sub-CA（最多两级）-> Contract Leaf`（深度不超过 4），仅接受 ECDSA P-256/P-521 与 Ed448/Ed25519，拒绝 RSA-SHA1 等淘汰算法。
2. **CA 约束与有效期嵌套核验**：逐级核对 `BasicConstraints`（根与 MO Sub-CA 必须 `cA=TRUE` 且遵守 `pathLenConstraint` 上限，合约叶证书严禁置位 `cA=TRUE`）与 `KeyUsage`（CA 必含 `keyCertSign`，叶证书必含 `digitalSignature`）；校验当前充电时间落在整条链交集有效期内，且子证书有效期不得超出父 CA 边界。
3. **EMAID 规范化与跨运营商越权阻断**：提取并校验合约叶证书 `Subject CN` 或 `SAN` 中的 EMAID（`<Country:2A><ProviderID:3AN><Instance:9AN>[<Check:1AN>]`，支持连字符归一与大小写规范化）；核对签发该叶证书的 MO Sub-CA 授权 `ProviderID` 范围，拦截跨运营商签发他人 EMAID。
4. **`GenChallenge` 单次消费与会话签名绑定**：核验 `AuthorizationReq` 的 8 字节 `SessionID`、16 字节 `GenChallenge` 与规范化 `SignedInfo` 摘要及 `SignatureValue`；组件维护有界挑战状态表，要求 `GenChallenge` 由当前会话签发、未超时且验签成功后立即作废，防止重放与跨桩劫持。

工程需包含 C++17 接口与实现、CMake 构建定义及单元测试，覆盖合法三级合约链与授权请求、非规范 DER、`pathLenConstraint` 越界、非 CA 充当中间 CA、跨运营商 EMAID 伪造与 `GenChallenge` 重放。
