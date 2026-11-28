企业 PKI 吊销验证中台在离线合并与查询 X.509 v2 基础吊销列表（Base CRL）与增量吊销列表（Delta CRL，RFC 5280 第 5.2.4 节）时，需要防止攻击者通过重放过期/冻结的旧 CRL、将不匹配的 Delta CRL（`BaseCRLNumber` 与当前 Base CRL 序号不符）强行合并、滥用范围受限的 `IssuingDistributionPoint`（IDP，如仅覆盖属性证书或仅覆盖部分 Reason Code 的分片 CRL）制造“未吊销”假象，或利用 `removeFromCRL`（Reason Code 8）错误解封永久吊销证书。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用 Go 标准库 `encoding/asn1`、`crypto/x509` 仅用于提取公钥/验签，核心 CRL 扩展解析与合并决策逻辑自行完整实现）：

1. **Base CRL 与 Delta CRL 严格 DER/扩展解析与签名/新鲜度核验**：解析原始 DER X.509 v2 CRL（`version == 1`），使用签发者 CA 公钥验证 `TBSCertList` 原始 DER 字节签名并校验签发者具备 `cRLSign` KeyUsage；强制校验 `thisUpdate <= now < nextUpdate`（拒绝过期冻结 CRL 及 `nextUpdate` 缺失）；解析核心扩展：`cRLNumber`（`2.5.29.20`，非负大整数）、`deltaCRLIndicator`（`2.5.29.27`，必须标记 `critical=TRUE`，标记该 CRL 为 Delta CRL 并携带 `baseCRLNumber`）、`authorityKeyIdentifier`、`issuingDistributionPoint`（`2.5.29.28`，`critical=TRUE`）；拒绝任何未知 `critical=TRUE` 扩展。
2. **RFC 5280 Base + Delta CRL 精确合并与 `removeFromCRL` 安全语义**：校验 Delta CRL 满足全部 RFC 5280 合并前提：(a) Base CRL 与 Delta CRL 签发者 DN、`AKI` 及 `IssuingDistributionPoint` 范围完全一致；(b) `Base.cRLNumber >= Delta.baseCRLNumber` 且 `Delta.cRLNumber > Base.cRLNumber`（拦截跨代失配与序号回滚）；(c) 合并吊销条目时正确处理 `certificateHold`（6）与 `removeFromCRL`（8）：仅当某序列号在 Base CRL 中处于临时挂起 `certificateHold` 状态时，Delta CRL 中的 `removeFromCRL` 才可将其恢复有效；若 Base CRL 中为永久吊销原因（如 `keyCompromise`、`cACompromise`、`superseded`）却在 Delta CRL 出现 `removeFromCRL`，直接判为非法解封违例并维持吊销状态。
3. **`IssuingDistributionPoint`（IDP）范围匹配与防分片漏检**：校验每个待查证书的 `CRLDistributionPoints` 与 CRL 的 `IDP` 一致性（包括 `onlyContainsUserCerts`/`onlyContainsCACerts`/`onlyContainsAttributeCerts`、`indirectCRL` 拒绝未授权间接签发者以及 `onlySomeReasons` 必须覆盖全部要求检查的吊销原因集合，防止仅检查 `affiliationChanged` 分片 CRL 漏掉 `keyCompromise` 吊销）。

交付 Go 包源码与 `go test` 单元测试（测试中动态生成 CA/叶证书与完整 DER Base/Delta CRL），覆盖合法 Base+Delta 合并与 `certificateHold -> removeFromCRL` 恢复、永久吊销证书非法 `removeFromCRL` 拦截、`Base.cRLNumber < Delta.baseCRLNumber` 失配拒绝、过期冻结 CRL 拦截、IDP `onlyContainsCACerts` 误用于叶证书拒绝以及 `onlySomeReasons` 覆盖不全拦截等场景。

## 实现：`crlmerge` 包

零外部依赖（仅 Go 标准库），核心 CRL 扩展解析与合并决策全部基于
`encoding/asn1` 自行实现；`crypto/x509` 只用于读取签发者公钥/SKI/KeyUsage
以及描述待查证书，验签使用 `crypto/rsa`、`crypto/ecdsa`。

### 文件结构

- `crlmerge/doc.go`：包文档与安全特性说明。
- `crlmerge/types.go`：OID、哨兵错误、ReasonCode/ReasonSet、IDP/AKI/CRL 等
  公开类型与 ASN.1 线格式结构。
- `crlmerge/parse.go`：严格 DER 解析、扩展解码、签名验证与新鲜度核验
  （`ParseCRL`、`CRL.Verify`）。
- `crlmerge/merge.go`：RFC 5280 5.2.4 Base+Delta 合并与
  `removeFromCRL` 安全语义（`Merge`、`VerifyAndMerge`）。
- `crlmerge/scope.go`：证书 `cRLDistributionPoints` 解析与 IDP 范围匹配
  （`CheckScope`、`CheckCertificate`）。
- `*_test.go`：动态生成 EC/RSA CA、叶证书与完整 DER Base/Delta CRL 的
  50+ 个单元测试，含与 `x509.CreateRevocationList` 的互操作测试。

### 典型用法

```go
merged, err := crlmerge.VerifyAndMerge(baseDER, deltaDER, issuerCert, time.Now())
if err != nil {
    // 用 errors.Is 分类：ErrExpiredCRL / ErrBaseNumberMismatch /
    // ErrInvalidSignature / ErrIDPMismatch ...
}
for _, v := range merged.Violations {
    // 非法 removeFromCRL 已被拦截，证书仍保持吊销
    _ = v
}
status, err := merged.CheckCertificate(leafCert)
// status.State: StateGood / StateHold / StateRevoked
```

### 运行测试

```
go test -race -count=1 ./...
```
