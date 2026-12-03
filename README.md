企业园区网路由器与工业交换机使用 SCEP（RFC 8894）向注册机构（RA）申领与续签设备证书。缺乏双向 TLS 时，攻击者常重放历史 `PKCSReq`、将他人 PKCS#10 CSR 塞入自身事务 ID 实施跨密钥劫持、在 `GetCertInitial` 轮询伪造 Nonce，或持低权限旧证签署续签请求却在 CSR 填报核心网关 `CN`/`SAN` 越权冒领。为该 RA 宿主开发零第三方依赖的 C++17 SCEP 注册鉴权库，摘要与验签回调由调用方注入。

核心协议与防线：
1. **`pkiMessage` 与 SCEP 属性校验**：按严格 ASN.1 DER 解析签名包与 PKCS#10 CSR，提取 `transactionID`（`2.16.840.1.113733.1.9.7`）、`messageType`（`PKCSReq=19`/`CertRep=3`/`GetCertInitial=20`/`GetCert=21`/`GetCRL=22`）、`pkiStatus`、`failInfo`、`senderNonce`（16B）与 `recipientNonce`（16B）；拒绝非规范 DER、缺失、标签错配或重复属性。
2. **`transactionID` 绑定与 CSR 验签**：核验 CSR 自签名（POP），强制 `transactionID` 等于 CSR `SubjectPublicKeyInfo` DER 的 SHA-256 十六进制摘要；拦截 MD5/SHA-1 弱算法。
3. **双 Nonce 防重放**：`PKCSReq` 须带全新 16B `senderNonce` 且禁带 `recipientNonce`；`CertRep` 须回显请求 `senderNonce` 为 `recipientNonce` 并附新 `senderNonce`；`GetCertInitial` 仅放行 `PENDING` 态 `transactionID` 且公钥一致的轮询。
4. **首次注册与续签边界**：自签名首次注册须校验 CSR `challengePassword`（`1.2.840.113549.1.9.7`）并单次作废；旧证续签须核验旧证链有效未吊销、在续签窗内，且旧证与新 CSR 的 `Subject DN` 及 `SAN` 集合完全一致。

附带 CMake 构建定义与 C++17 单测，覆盖口令单次消费、旧证续签、`PENDING` 轮询、`transactionID` 失配、双 Nonce 重放与续签篡改 SAN 越权。
