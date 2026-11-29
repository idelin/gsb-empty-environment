为全球路由安全 RPKI 信任仓库校验引擎实现可导入的 Go RPKI 签名对象（RFC 6488）与 Manifest（RFC 9286）防回滚校验包（仅使用 Go 标准库、零第三方依赖，供仓库同步服务调用）：
1. 按 ITU-T X.690 DER 严格规则解码 RFC 6488 / RFC 5652 SignedData 封装及 Manifest eContentType（OID 1.2.840.113549.1.9.16.1.26），拒绝不定长编码、非规范长度、SET OF 顺序违规及外层尾部垃圾字节；核验内嵌 EE 证书有效期与公钥签名，并确认 SignedAttributes 中的 messageDigest 与实际 eContent 的 SHA-256 摘要完全一致。
2. 按 RFC 9286 解析 Manifest eContent（version=0、非负大整数 manifestNumber、thisUpdate/nextUpdate 时间窗、SHA-256 算法标识与 fileList 文件名及哈希列表），严格拦截含路径分隔符或 .. 的恶意文件名、重复文件名、缺失托管文件以及实际文件 SHA-256 与清单不符的篡改。
3. 实现按颁发者密钥标识（AKI）隔离的 Manifest 防回滚与防冻结状态机：校验新到达 Manifest 的 manifestNumber 严格大于已提交版本且 thisUpdate 不得倒退，拒绝过期清单（当前时间晚于 nextUpdate）与旧序列号重放攻击。
提供完整的 go test -race 单元测试，覆盖合法 DER SignedData 与 Manifest 全链校验、非规范 DER 与摘要篡改拒收、路径遍历文件名与文件哈希失配拦截、manifestNumber 回滚与过期清单阻断及并发仓库更新安全。

---

## 实现说明（Go `rpki` 包，零第三方依赖，仅标准库）

### 包结构

| 文件 | 职责 |
| --- | --- |
| `der.go` | ITU-T X.690 严格 DER 解码器：拒绝不定长（0x80）、非规范长/短长度、前导 0x00/0xff 非最小 INTEGER、SET OF 非字典序、外层尾部垃圾字节、高标签号标识等 |
| `oids.go` | 预编码 OID 常量（id-signedData、id-rpkiManifest 1.2.840.113549.1.9.16.1.26、SHA-256、sha256WithRSAEncryption、三个 SignedAttribute、SKI/AKI 等） |
| `cms.go` | RFC 5652/RFC 6488 SignedData 严格解析与校验：版本必须为 3、仅 SHA-256 摘要与 sha256WithRSAEncryption 签名且参数字段必须缺省、SignedAttrs 仅允许 contentType/messageDigest/signingTime、messageDigest 必须等于 eContent 的 SHA-256、禁止 CRL 与 unsignedAttrs、RSASSA-PKCS1-v1_5 验签 |
| `cert.go` | 内嵌 EE 证书有效期（含时钟偏差容忍）、EE 角色/digitalSignature/RSA ≥2048 校验，可选父 CA 链接与 AKI=CA SKI 核对 |
| `manifest.go` | RFC 9286 Manifest eContent 解析（version=0、非负大整数 manifestNumber、GeneralizedTime 时间窗、SHA-256 fileHashAlg、fileList），拦截路径分隔符/`..`/重复文件名，按清单核对托管文件 SHA-256（缺失/篡改/多余文件报告） |
| `store.go` | 按 AKI（hex key）隔离的防回滚/防冻结状态机：manifestNumber 严格递增、等号重放拒绝、thisUpdate 不得倒退、now > nextUpdate 即过期拒绝；提供 `MemoryStore` 与原子替换的 `JSONFileStore` |
| `doc.go` | 包级文档与典型调用示例 |

### 主要 API

- `ParseSignedObject(raw []byte) (*SignedObject, error)` — 严格 DER 解析 CMS ContentInfo/SignedData
- `(*SignedObject).Verify(VerifyOptions) error` — EE 证书窗口、可选 CA 链、RSA-SHA256 签名验证
- `ParseManifest(eContent []byte) (*Manifest, error)` — RFC 9286 Manifest 严格解析
- `(*Manifest).VerifyFiles(fs.FS, FileVerifyOptions) error` — 托管文件缺失/哈希失配/多余文件检查
- `NewValidator(StateStore, ...ValidatorOption)` 与 `(*Validator).ValidateAndAccept(...)` — 解析→验签→Manifest→防回滚状态机一体化入口

### 测试

```sh
go vet ./...
go test -race -count=1 ./...
go test -cover ./...
```

测试自带 DER 编码器与 RSA/CA/EE 证书夹具，覆盖：合法全链校验、不定长/非规范长度/SET OF 乱序/尾部垃圾/非最小 INTEGER 拒收、messageDigest 与 eContent 篡改拒收、路径遍历与重复文件名、文件缺失与哈希失配、manifestNumber 回滚/重放、thisUpdate 倒退、过期清单、AKI 隔离、32 goroutine 并发更新与多 AKI 并发（`-race`）。
