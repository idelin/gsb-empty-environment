无密码认证后端在注册 FIDO2/WebAuthn 硬件安全密钥时，需要对浏览器提交的原始 `attestationObject` 字节流执行严格的确定性 CBOR 解码、Authenticator Data 解析以及多格式 Attestation Statement（`packed` 与 `tpm`）密码学验签，防止攻击者利用非规范 CBOR 重复键覆盖（Duplicate Map Keys）、伪造 `rpIdHash`/`UP`/`UV` 标志、篡改 `AAGUID` 冒充企业级 FIPS 认证密钥或重放其他会话的 `clientDataHash`。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用 Go 标准库）：

1. **严格确定性 CBOR（RFC 8949 / CTAP2 Canonical CBOR）解码器**：自行实现 CBOR 解码器并强制执行 CTAP2 规范化规则：禁止不定长编码（Indefinite-length）、禁止非最短整数长度编码、禁止 Map 中出现重复键、严格校验 Map 键按字节长度升序再按字典序排列、禁止尾部未消费字节及嵌套深度超限，彻底阻断双义性 CBOR 解析绕过。
2. **Authenticator Data 与 COSE_Key 严格解析**：从 `authData` 原始字节解析 32 字节 `rpIdHash`（校验与 `SHA-256(expectedRPID)` 一致）、1 字节 `flags`（强制校验 `UP=1`、按策略校验 `UV`、`AT=1` 存在 Attested Credential Data）、4 字节大端 `signCount`、16 字节 `AAGUID`、2 字节 `credentialIdLength`、`credentialId`（<= 1023 字节）以及 `credentialPublicKey`（COSE_Key CBOR 解码，支持 ES256 `alg=-7`/`crv=1` 与 RS256 `alg=-257`，拒绝坐标长度不符、重复键或缺失必需参数）。
3. **`packed` 与 `tpm` Attestation Statement 完整验签与证书属性核验**：
   - **`packed`（Full & Self Attestation）**：计算 `sigData = authData || clientDataHash`；Full 模式下校验 `x5c` 叶证书满足 WebAuthn 规范（Version 3、BasicConstraints `cA=false`、Subject 含 `OU=Authenticator Attestation`、若含 FIDO `AAGUID` 扩展 `1.3.6.1.4.1.45724.1.1.4` 必须与 `authData.AAGUID` 精确一致）并验证证书链至可信根；Self 模式下使用 `credentialPublicKey` 验签并确认不含 `x5c`。
   - **`tpm` Attestation**：校验 `ver == "2.0"`，解析大端 `certInfo`（`TPMS_ATTEST`：`magic == 0xFF544347`、`type == 0x8017` `TPM_ST_ATTEST_CERTIFY`、`extraData == Hash(authData || clientDataHash)`、`attested.certify.name` 匹配 `Hash(pubArea)`）与 `pubArea`（`TPMT_PUBLIC` 公钥与 `credentialPublicKey` 完全一致），并验证 AIK 证书链对 `certInfo` 的签名。

交付 Go 包源码与 `go test` 单元测试，覆盖合法 `packed`（Full/Self）与 `tpm` 注册验证、非规范 CBOR 重复键/非最短长度拒绝、证书扩展 `AAGUID` 与 `authData` 不一致阻断、`tpm` `certInfo` `extraData`/`pubArea` 篡改拦截以及 `rpIdHash`/`UP` 违例阻断等攻防场景。
