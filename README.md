工业物联网与边缘基础设施在执行零接触设备入网引导时，遵循 BRSKI（RFC 8995）与制造商凭证规范（Voucher，RFC 8366）：新设备（Pledge）凭出厂 `IDevID` 证书向域注册器（Registrar）发起引导，注册器转请制造商授权服务（MASA）签发绑定该域根证书的 Voucher。攻击者常劫持局域网充当伪造 Registrar 诱骗设备信任恶意域锚点、重放他机历史 Voucher、用无 `nonce` 离线凭证冒充实时凭证绕过新鲜度检查，或篡改 `assertion` 级别伪造所有权核验。为该 Go 引导认证宿主编写零外部依赖、仅用标准库的可导入 `brski` 凭证核验包，外层签名通过调用方回调校验。

核心格式与安全不变量：
1. **严格 Voucher（RFC 8366）解析**：解析 `ietf-voucher:voucher` JSON（拒绝未知关键字段、重复键与尾随垃圾），提取 `created-on`、`expires-on`（RFC 3339）、`assertion`（仅允许 `verified`/`logged`/`proximity`）、`serial-number`、`idevid-issuer`、`pinned-domain-cert`（Base64 DER X.509）、`domain-cert-revocation-checks` 与 `nonce`（不少于 16 字节）。
2. **`IDevID` 绑定与伪造域锚点阻断**：核验 Voucher 外层签名命中预置 MASA 信任锚；强制 `serial-number` 与 Pledge `IDevID` 序列号一致（`idevid-issuer` 存在时匹配签发者标识）；用标准库 `crypto/x509` 解析 `pinned-domain-cert`，确认当前 Registrar TLS 证书链归属该域锚点，阻断伪造注册器。
3. **`nonce` 新鲜度与离线降级拦截**：实时引导策略下强制携带 `nonce` 且常量时间匹配本次 Pledge 随机值（单次消费作废），拒绝 `nonce-less` 离线降级；核验 `created-on <= now < expires-on` 且禁止同时缺少 `nonce` 与 `expires-on`；校验 `assertion` 满足最低保证级别。

提供 `go.mod`、Go 包源码与 `testing` 单测，覆盖实时与离线引导、`serial-number` 失配、`pinned-domain-cert` 域锚点不符、`nonce` 重放与 `nonce-less` 降级、过期凭证及 `assertion` 级别不足拒收。

---

## 实现交付：`brski` 包

`brski/` 是零外部依赖、仅使用 Go 标准库的可导入凭证核验包（模块路径 `formal.local/w04-940909e00a/brski`）。

**源码结构**

- `brski/voucher.go`：RFC 8366 严格解析。基于 `encoding/json` token 流手写两级解析，拒绝未知字段、重复键、非字符串叶子与尾随垃圾；校验 `assertion` 枚举（`verified`/`logged`/`proximity`）、RFC 3339 时间、Base64 DER `pinned-domain-cert`（`crypto/x509` 解析）与不少于 16 字节的 `nonce`；`idevid-issuer` 按 RFC 8366 的 IDevID Authority Key Identifier 二进制解码。
- `brski/verify.go`：核验主管线 `Verifier.Verify`：严格解析 → 调用方外层签名回调 → `assertion` 最低级别 → `created-on <= now < expires-on` 窗口与“nonce/expires-on 至少其一” → IDevID 序列号与 AKI 绑定 → Registrar TLS 链对 `pinned-domain-cert` 锚点校验 → 实时模式 nonce 常量时间匹配与单次消费。
- `brski/anchor.go`：序列号归一化匹配（十进制/十六进制/冒号分隔）、`idevid-issuer` AKI 多编码匹配（原始 keyIdentifier、完整 DER AKI extnValue、`AuthorityKeyIdentifier` SEQUENCE、证书兜底）、`x509.Certificate.Verify` 域锚点链校验与 `tls.ConnectionState` 集成 helper。
- `brski/nonce.go`：`NonceStore` 接口与并发安全的 `MemoryNonceStore`（原子单次消费，重放返回 `ErrNonceReplay`），可替换为 Redis 等共享存储。
- `brski/errors.go`：全部拒收原因的 sentinel 错误，调用方用 `errors.Is` 分类。
- `brski/brski_test.go`、`brski/testkit_test.go`：完整 PKI 夹具（MASA 锚点、域根→中间 CA→Registrar 叶证书、伪造域、工厂 CA→IDevID）与场景测试。

**外层签名边界**

外层签名（CMS SignedData / JWS / COSE / 裸签名）由宿主通过 `brski.SignatureFunc` 回调校验，回调闭包必须基于预置 MASA 信任锚完成验签；包本身不引入 CMS/JWS 依赖。测试用 ECDSA-P256 + SHA-256 ASN.1 签名模拟该回调。

**快速使用**

```go
verifier := brski.New(myMASAAnchorSignatureCallback, brski.DefaultPolicy())
report, err := verifier.Verify(&brski.Request{
    VoucherJSON:    voucherJSON,   // ietf-voucher:voucher 原始 JSON（被签名字节）
    OuterSignature: envelopeSig,    // 外层签名，交给回调
    IDevID:         pledgeIDevID,   // Pledge 出厂 IDevID
    RegistrarChain: tlsState.PeerCertificates,
    ExpectedNonce:  pledgeNonce,    // 本次实时引导随机值（>=16 字节）
})
```

离线引导使用 `brski.Policy{Mode: brski.ModeOffline, MinAssertion: brski.AssertionLogged, Now: ...}`，接受带 `created-on/expires-on` 时间窗的 nonce-less 凭证。

**验证命令**

```sh
gofmt -l brski/
go vet ./...
go test -count=1 -race ./...
go test -count=1 -cover ./brski/
```
