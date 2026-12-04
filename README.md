云原生设备身份颁发服务（PKI RA）需要在后端引入一个仅依赖 Go 标准库的可导入包，实现 RFC 7030（EST）核心注册接口的协议校验与通道绑定核验。包需支持编码和解析 /csrattrs 返回的 ASN.1 DER CsrAttrs 序列（区分纯 OID 与 Attribute 结构），解析 /simpleenroll 与 /simplereenroll 提交的 PKCS#10 CSR（支持 DER 与 Base64 传输编码），提取其中的 challengePassword 属性并与底层 TLS 会话提供的 tls-unique 字节流按 Base64 恒定时间比对，实现防中间人转发的持有证明绑定。针对 /simplereenroll 续签流程，须将新 CSR 的 Subject 与 SubjectAltName 集合与客户端当前 mTLS 证书逐项核对，阻断未经授权的新增 SAN、主体篡改、缺失通道绑定或弱签名算法降级。交付 Go 包源码与单元测试，覆盖 csrattrs 编解码、通道绑定校验与续签越权拦截。

## `est` 包

实现位于 `est/`，仅依赖 Go 标准库（`crypto/x509`、`encoding/asn1`、
`encoding/base64`、`crypto/subtle` 等），导入路径为
`formal.local/w05-7cd14b2076/est`。

### 能力

- `CsrAttrs.MarshalDER` / `CsrAttrs.UnmarshalDER`：RFC 7030 §4.5.2 的
  `CsrAttrs` 序列 DER 编解码，区分裸 OID 与带值的 `Attribute` 结构，
  并提供 `HasOID`、`Attribute` 查询。
- `ParseCSR`：解析 PKCS#10 CSR，接受裸 DER 或四种 Base64 传输编码
  （Std/RawStd/URL/RawURL，容忍换行），并校验 CSR 自签名。
- `ChallengePassword`：提取 PKCS#9 `challengePassword`
  （OID 1.2.840.113549.1.9.7），支持 UTF8/Printable/IA5/T61/BMP 字符串。
- `VerifyChannelBinding` / `VerifyCSRChannelBinding`：将 CSR 中 Base64 编码
  的 challengePassword 与 TLS 会话的 tls-unique（RFC 5929）用
  `crypto/subtle.ConstantTimeCompare` 恒定时间比对，阻断中间人转发。
- `VerifyReenroll`：RFC 7030 §3.2.3 续签授权，联合校验自签名、通道绑定、
  Subject 一致性、SAN 集合 containment（禁止新增、允许删减）、弱签名与
  哈希强度降级，所有违规通过 `errors.Join` 一并返回。

### 测试

`go test ./...` 运行单元测试，覆盖 csrattrs 编解码（含畸形输入与 DER
布局断言）、DER/Base64 CSR 解析、通道绑定匹配与各类失配、续签的主体篡改、
越权 SAN、缺失绑定、弱签名/降级与签名篡改拦截。
