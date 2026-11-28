互联网路由安全（RPKI）依赖方验证器（Relying Party Validator）在离线校验从 RRDP/RSYNC 仓库同步下来的 RPKI 签名对象（RFC 6488）——特别是 Manifest（`.mft`，RFC 9286）与 Route Origin Authorization（`.roa`，RFC 9582）——时，需要防御恶意仓库或中间人发起的 Manifest 回滚降级（降低 `manifestNumber`）、截断/替换目录内 `.roa` 文件（清单哈希失配或缺失文件）、利用未获父 CA 授权的越权 IP 前缀签发虚假 ROA（违反 RFC 3779 继承约束）以及 `maxLength < prefixLength` 畸形路由注入。请在当前仓库中实现一个可导入的 Go 包（零外部依赖，仅使用 Go 标准库）：

1. **RFC 6488 RPKI Signed Object 通用 DER/PKCS#7 外壳严格验证**：校验严格 ASN.1 DER 规范性（拒绝不定长、非最短长度与尾部走私），解析外层 SignedData，强制核验：(a) 仅允许 **1 条** `SignerInfo` 且算法为 SHA-256 + RSA/ECDSA；(b) 必须包含 **1 张**内嵌 EE（End-Entity）证书，使用该 EE 证书验签 `DER(SET OF signedAttrs)` 并验证 EE 证书由上级 CA 证书签发且未过期/未吊销；(c) EE 证书不得为 `cA=TRUE` 且必须携带 RFC 3779 `ipAddrBlocks` 扩展（`1.3.6.1.5.5.7.1.7`）。
2. **Manifest（`.mft`，OID `1.2.840.113549.1.9.16.1.26`）完整性与防回滚验证**：解析 `Manifest` ASN.1 结构（`version == 0`、`manifestNumber` 非负大整数、`thisUpdate`/`nextUpdate` 时间窗、`fileHashAlg == SHA-256`、`fileList` 的 `(IA5String file, BIT STRING hash)` 列表）；强制校验：(a) 新 Manifest 的 `manifestNumber` 严格大于本地缓存的上一版序号且 `thisUpdate` 不倒退（阻断回滚重放攻击）；(b) 拒绝 `fileList` 中包含路径分隔符（`/`、`\`、`..`）或重复文件名；(c) 核验仓库目录内每个列出的文件（`.roa`/`.crl`/`.cer`）均实际存在且其 SHA-256 精确匹配 `fileList` 声明哈希，按 RFC 9286 策略凡存在任一缺失或哈希失配文件即判定整个 Manifest 失效（Fail-Closed）。
3. **ROA（`.roa`，OID `1.2.840.113549.1.9.16.1.24`）与 RFC 3779 IP 前缀子集继承硬核验**：解析 `RouteOriginAttestation`（`version == 0`、`asID` 非负 32 位 ASN、`ipAddrBlocks` 按地址族 IPv4 `0x0001`/IPv6 `0x0002` 分组的 `(address BIT STRING, maxLength OPTIONAL)`）；严格校验：(a) 所有前缀编码无多余尾部 1 位、前缀长度合法（IPv4 0–32，IPv6 0–128），若存在 `maxLength` 则必须满足 `prefixLength <= maxLength <= familyMax`；(b) 解析父 CA 证书与 EE 证书的 RFC 3779 `ipAddrBlocks` 扩展，强制验证 ROA 声明的每一个 IP 前缀都是 EE 证书授权 IP 集合的**严格子集**，且 EE 证书授权集合是父 CA 授权集合的**严格子集**，彻底阻断受限 CA 越权签发其他运营商 IP 段的路由劫持 ROA。

交付 Go 包源码与 `go test` 单元测试（测试中动态生成带 RFC 3779 扩展的 CA/EE 证书与完整 DER `.mft`/`.roa` 对象），覆盖合法 Manifest+ROA 验证、Manifest 序号回滚拦截、目录缺失或篡改单个 `.roa` 触发 Fail-Closed、`fileList` 含 `../` 拦截、ROA 前缀超出父 CA/EE RFC 3779 授权范围阻断以及 `maxLength < prefixLength` 拒绝等攻防场景。

## 实现：`rpki` 包（仅 Go 标准库）

代码位于 `rpki/`，零外部依赖，`go test ./...` 即可运行（44 个测试，含 `-race` 校验）。

### 文件结构

- `der.go`：严格 DER 规范性检查器，拒绝不定长、非最短长度/整数、构造型原始类型、非规范布尔/时间、SET 乱序与尾部走私。
- `oids.go`：算法、CMS 内容类型与证书扩展 OID 常量。
- `ipset.go`：RFC 3779 `ipAddrBlocks` 扩展解析（prefix/range/inherit），`IPSet` 区间归一化与 `SubsetOf`/`ProperSubsetOf` 子集判定。
- `cms.go`：RFC 6488 CMS SignedData 外壳验证（单 SignerInfo、单 EE 证书、SHA-256 + RSA/ECDSA、signedAttrs 重编码验签、EE 证书链/有效期/CRL/cA=FALSE/IP 扩展强制）。
- `manifest.go`：RFC 9286 Manifest 解析、防回滚（序号严格递增 + thisUpdate 不倒退）、危险文件名拦截与目录 Fail-Closed 哈希核对。
- `roa.go`：RFC 9582 ROA 解析、BIT STRING/maxLength 合法性与 ROA ⊆ EE ⊆ CA 的 RFC 3779 继承硬核验。

### 入口 API

```go
v := rpki.NewValidator()

// 通用签名对象外壳
obj, err := v.VerifySignedObject(signedBytes, parentCACert)

// Manifest：previous 为本地缓存的上一版状态（首次传 nil）
mft, state, err := v.VerifyManifest(mftBytes, parentCACert, repoDir, previous)

// ROA：内部完成 ROA ⊆ EE ⊆ CA 授权链校验
roa, err := v.VerifyROA(roaBytes, parentCACert)
```

CRL 通过 `Validator.AddCRL` 注册；时间源可用 `Validator.SetClock` 注入，便于离线/可重复验证。所有失败路径返回包内定义的哨兵错误（如 `ErrManifestRollback`、`ErrFileHashMismatch`、`ErrROAUnauthorized`、`ErrEEUnauthorizedByCA`、`ErrROAMaxLength`），可用 `errors.Is` 精确判别。
