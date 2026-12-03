运营商基站与企业 PKI 注册机构（RA）采用 CMPv2 / CMPv3（RFC 4210 / 9480）管理设备证书（`ir`、`cr`、`kur`、`rr`）。由于 `PKIMessage` 同时支持口令 MAC 保护（`PBMAC1` / `PasswordBasedMac`）与旧证签名保护，攻击者常压低 `PBMAC1` 迭代次数爆破口令、在 `kur` 更新中借低权限旧证篡改 `CertTemplate` 的 `Subject`/`SAN`、伪造私钥持有证明（POPO），或跨事务重放 `senderNonce`。为该 RA 宿主实现零第三方依赖的 C++17 CMP 状态机与核验库，PBKDF2/HMAC/验签回调由调用方注入。

核心解码与安全不变量：
1. **严格 DER `PKIMessage` 与 `PKIHeader`**：解码 `{ header, body, protection, extraCerts }`，拒绝不定长与非最短编码；校验 `pvno` 仅允许 `cmp2000(2)` 或 `cmp2021(3)`，`messageTime` 落在时钟偏移窗口，`transactionID` 非空，`senderNonce` 严格 16 字节且未命中重放表，响应 `recipNonce` 回显请求 `senderNonce`。
2. **`PBMAC1` / `PasswordBasedMac` 防降级**：对 `ProtectedPart = SEQUENCE { header, body }` 核验保护值；MAC 保护要求盐值不少于 16 字节、迭代次数 `>= 10000` 且禁用 MD5/SHA-1，常量时间比对；签名保护按信任锚核验 `extraCerts` 链。
3. **RFC 4211 证书模板与 POPO 绑定**：解析 `CertReqMsg`、`CertTemplate` 与 `ProofOfPossession`，验签请求方对 `CertRequest` DER 原文签名；`kur` 更新须确认保护旧证有效未吊销，且新 `Subject` 与扩展权限未越出旧证边界。
4. **事务状态机闭环**：追踪 `transactionID` 跃迁（`ir/cr/kur -> ip/cp/kup -> certConf -> pkiConf`），拒绝跨事务混用、重复 `certConf` 或 `certHash` 失配。

随库附带 CMake 工程与 C++17 测试集，验证合法 `ir`/`kur`、`PBMAC1` 弱迭代与短盐、POPO 伪造、`kur` 越权改 Subject、`senderNonce` 重放与 `recipNonce` 错配。
