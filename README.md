代码签名与电子存证系统在验证第三方可信时间戳机构（TSA）返回的 RFC 3161 原始 ASN.1 DER `TimeStampResp` 令牌时，需要防御攻击者利用非规范 BER 编码走私、重放其他文件的 `TimeStampToken`（`messageImprint` 不匹配）、剥离或伪造 `nonce` 绕过新鲜度绑定、使用缺失 `critical` `id-kp-timeStamping` EKU 的普通证书冒充 TSA，以及篡改 `TSTInfo` 中的 `genTime`/`accuracy` 伪造历史签发时间。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用 Go 标准库）：

1. **严格 ASN.1 DER 解码与 `TimeStampResp` / `PKIStatusInfo` 校验**：自行校验顶层 DER 规范性（拒绝不定长编码、非最短长度编码、构造型原始类型与尾部未消费字节），解析 `TimeStampResp` 中的 `PKIStatusInfo`（仅接受 `status == 0 (granted)` 或 `1 (grantedWithMods)`，拒绝 `rejection`/`waiting`）与 `timeStampToken`（PKCS#7 SignedData 容器，OID `1.2.840.113549.1.7.2`）。
2. **内嵌 SignedData 与 `TSTInfo`（OID `1.2.840.113549.1.9.16.1.4`）完整验签与绑定**：验证 `encapContentInfo.eContentType` 必须精确为 `id-ct-TSTInfo`；校验 `SignerInfo` 必须包含 `signedAttrs`（覆盖 `contentType`、`messageDigest` 与推荐的 `signingCertificate`/`signingCertificateV2` 哈希绑定）且 `messageDigest` 精确等于原始 `TSTInfo` DER 字节的 SHA-256/SHA-384 摘要；使用 TSA 证书公钥验签 `DER(SET OF signedAttrs)` 并验证 TSA 证书链至信任锚；**强制执行 RFC 3161 第 2.3 节 TSA 证书硬门禁**：TSA 叶证书的 Extended Key Usage 扩展必须标记为 `critical=TRUE` 且**有且仅有** `id-kp-timeStamping`（`1.3.6.1.5.5.7.3.8`），拒绝混带 `serverAuth`/`codeSigning` 或非 critical 的伪造 TSA 证书。
3. **`TSTInfo` 语义字段严格核验**：解析 `version == 1`、`policy`（校验在允许策略 OID 白名单内）、`messageImprint`（校验哈希算法仅允许 SHA-256/SHA-384/SHA-512，拒绝 MD5/SHA-1 降级，且 `hashedMessage` 与待证原始数据实测摘要完全一致）、正整数 `serialNumber`、`genTime`（严格 RFC 5280 GeneralizedTime 格式，拒绝非 UTC `Z` 时区或非法日期，且必须落于 TSA 证书有效期内）、可选 `accuracy`（校验秒/毫秒/微秒范围合法且不超过策略上限）及 `nonce`（当请求携带 `nonce` 时强制要求响应 `TSTInfo.nonce` 存在且逐字节相等，严禁剥离 `nonce`）。

交付 Go 包源码与 `go test` 单元测试（测试中动态签发完整 DER 证书链与 RFC 3161 Token），覆盖合法 RFC 3161 验签、非 critical 或含多余 EKU 的伪造 TSA 证书拦截、`nonce` 剥离/不匹配拒绝、`messageImprint` 算法降级与摘要篡改拦截、`genTime` 超出 TSA 证书有效期以及非最短 BER 长度拒绝等攻防场景。

## 实现交付：`rfc3161` 包

零外部依赖，仅使用 Go 标准库（`encoding/asn1`、`crypto/x509`、`crypto/ecdsa`、`crypto/rsa` 等）。

### 文件结构

- `rfc3161/der.go` — 递归严格 DER 扫描器：拒绝不定长、非最短长度、原始类型构造型编码、非最短 INTEGER/OID、非法 BOOLEAN/BIT STRING 与尾部未消费字节。
- `rfc3161/types.go` — RFC 3161 / RFC 5652 ASN.1 结构、OID 常量、哨兵错误与可选整数编解码。
- `rfc3161/verify.go` — 端到端验签入口 `VerifyTimeStampResponse` 与主流程编排。
- `rfc3161/helpers.go` — 摘要/签名 OID 映射、证书链与 EKU 硬门禁、signedAttrs/ESS 绑定、TSA 验签。
- `rfc3161/semantics.go` — `TSTInfo` 语义核验（version/policy/messageImprint/nonce/genTime/accuracy）。
- `rfc3161/*_test.go` — 动态三级证书链（root → intermediate → TSA leaf）与完整 RFC 3161 Token 构造器及攻防用例。

### 安全策略要点

1. **严格 DER**：任何结构解析前先通过自研递归扫描器，BER 非最短长度、不定长、构造型原始类型一律拒绝。
2. **PKIStatusInfo**：仅接受 `granted(0)` / `grantedWithMods(1)`；`rejection(2)`、`waiting(3)` 直接拒绝。
3. **CMS 绑定**：外层必须为 `id-signedData`，`eContentType` 必须精确为 `id-ct-TSTInfo`；`signedAttrs` 强制存在，`contentType`、`messageDigest`（对原始 TSTInfo DER 实测 SHA-2 摘要）、`signingCertificateV2` 证书哈希逐一绑定；签名针对 `DER(SET OF signedAttrs)` 验证。
4. **TSA 硬门禁（RFC 3161 §2.3）**：叶证书 EKU 扩展必须 `critical=TRUE` 且有且仅有 `id-kp-timeStamping`，混带 `serverAuth`/`codeSigning`、非 critical 或缺失扩展均拒绝；链验证以 `ExtKeyUsageTimeStamping` 约束并锚定调用方信任根。
5. **TSTInfo 语义**：`version==1`、策略 OID 白名单、`messageImprint` 仅限 SHA-256/384/512（MD5/SHA-1 拒绝）且摘要与待证数据实测一致、正整数 serial、`genTime` 严格 `YYYYMMDDHHMMSSZ` 且落于叶证书有效期、accuracy 范围与策略上限、请求 nonce 存在时响应 nonce 必须逐字节相等。

### 使用方式

```go
import "formal.local/w29-71d2312c21/rfc3161"

ts, err := rfc3161.VerifyTimeStampResponse(rawDER, rfc3161.Options{
    TrustedRoots:       roots,
    AllowedPolicies:    []asn1.ObjectIdentifier{{1, 2, 3, 4, 5}},
    Data:               archivedBytes,
    ExpectedNonce:      requestNonce, // nil 表示请求未携带 nonce
    MaxAccuracySeconds: 30,
})
```

失败时返回的错误可通过 `errors.Is` 匹配 `rfc3161.ErrInvalidDER`、`ErrInvalidTSACertificate`、`ErrNonce`、`ErrMessageImprint`、`ErrGenTime` 等哨兵错误分类处置。

### 运行测试

```sh
go test ./...
go vet ./...
```
