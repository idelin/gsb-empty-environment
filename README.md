# dane — Go DANE（RFC 6698 / RFC 7671）TLSA 核验包

面向邮件传输代理（MTA）与安全客户端的 TLS 握手层 DANE 核验库。模块仅依赖
Go 标准库，提供 TLSA 记录编解码、`(Usage, Selector, MatchingType)` 全组合
证书/公钥摘要比对、DNSSEC 强制门控，以及“存在有效 TLSA 绑定时禁止回退普通
PKIX 信任锚”的防降级策略决策，并附带覆盖全部策略组合与防降级场景的单元测试。

- 模块路径：`formal.local/w04-f7a0b3d236`（`go 1.22`，实测 Go 1.24.2）
- 包名：`dane`（模块根目录即包目录）
- 第三方依赖：无（`go.mod` 没有任何 `require`，`GOPROXY=off go test ./...` 通过）

## 需求与 RFC 对照

| 交付要求 | 实现位置 | 说明 |
| --- | --- | --- |
| 可导入的 DANE 核验包 | `tlsa.go` / `verify.go` / `handshake.go` | 纯 Go、标准库实现，可直接被 MTA/客户端握手代码导入 |
| DNSSEC 校验通过为强制前提 | `RecordSet.DNSSECSecure` + `Verify`/`Authenticate` | 非安全 RRset 一律返回 `ErrDNSSECNotValidated`，绝不使用其记录 |
| Usage × Selector × MatchingType 精确比对 | `tlsa.go`、`verify.go` | 4×2×3 共 24 种组合均有表驱动测试 |
| 按 Usage 确定比对目标与附加策略 | `evaluateRecord` 及四个 `evaluate*` | EE 对叶子；TA 对链上/锚定 CA；0/1 额外强制 PKIX |
| 存在有效绑定阻断弱信任锚降级 | `Authenticate` + `ErrDowngradeBlocked` | 有可用安全 TLSA 但核验失败时硬失败，不返回 PKIX 接受结果 |
| 各类策略组合与防降级单元测试 | `*_test.go` | 23+ 顶层测试、24 个矩阵子用例、race 检测通过 |

## TLSA 策略矩阵

字段语义遵循 RFC 6698 §2.1 与 RFC 7671：

| Usage | 名称 |  association 比对目标 | 附加强制策略 |
| --- | --- | --- | --- |
| `0` | `PKIX-TA` | PKIX 验证路径中的 CA（呈现链 CA、已验证链证书、或精确证书关联重建的 CA） | 必须通过 PKIX 路径验证；`ServerName` 非空时执行名称检查 |
| `1` | `PKIX-EE` | 服务器叶子证书 `chain[0]` | 必须通过 PKIX 路径验证与名称检查 |
| `2` | `DANE-TA` | 链中 CA（或 `Exact + Cert` 关联本身解析出的 CA），并以该 CA 为唯一锚重建叶子路径 | 叶子必须能链到被钉住的锚（支持截断链/根未下发场景） |
| `3` | `DANE-EE` | 服务器叶子证书 `chain[0]` | 无需 PKIX、无需名称检查（记录绑定确切证书，RFC 7671 §5.1） |

Selector：

- `SelectorCertificate(0)`：对完整 DER 证书 `x509.Certificate.Raw` 取选择字节。
- `SelectorSPKI(1)`：对 `x509.Certificate.RawSubjectPublicKeyInfo`（SubjectPublicKeyInfo DER）取选择字节。

MatchingType：

- `MatchingExact(0)`：关联数据与选择字节逐字节相等。
- `MatchingSHA256(1)`：关联为选择字节的 SHA-256 摘要（固定 32 字节）。
- `MatchingSHA512(2)`：关联为 SHA-512 摘要（固定 64 字节）。

所有比对均使用 `crypto/subtle` 常量时间比较；记录长度与字段取值在 `TLSA.Valid`/
`TLSA.Validate` 中校验，保留值/私有值记录视为“不可用”并跳过。

## DNSSEC 边界

DANE 的信任根是 DNSSEC，因此本包把 DNSSEC 状态作为不可绕过的门控：

- `RecordSet.DNSSECSecure == false` 的集合不会被 `Verify`/`Authenticate` 接受。
- 内置 `DNSResolver` 仅用标准库实现最小 DNS 线协议：构造 TLSA（type 52）查询、
  解析压缩域名与 RDATA、读取响应 AD 位设置 `DNSSECSecure`、TC 置位时自动从
  UDP 回退到 TCP（2 字节长度前缀分帧），并处理 RCODE。它应指向执行 DNSSEC
  验证的递归解析器（如本机 Unbound/系统 validating resolver）；AD 位即“该
  RRset 已通过 DNSSEC 验证”的信号。
- 若应用自带 DNSSEC 校验器（自行验证 RRSIG/DNSKEY/DS 链），实现
  `TLSAFetcher` 接口或直接构造 `RecordSet{DNSSECSecure: true, ...}` 即可，
  核验引擎与解析层完全解耦。

## 防降级决策语义

`Authenticate(rs, chain, opts)` 是握手层应调用的策略入口：

1. `rs == nil` 或没有任何记录（NODATA/NXDOMAIN）：不存在 DANE 绑定，按普通
   PKIX 验证链，返回 `Decision{Method: MethodPKIX, UsedPKIXFallback: true}`。
2. 记录集非空但 `DNSSECSecure == false`：返回 `ErrDNSSECNotValidated`，失败关闭。
3. DNSSEC 安全但全部记录不可用（未知 Usage/Selector/MatchingType 或畸形）：
   对应 RFC 6698 §4.1 的“zero usable certificate associations”，回退普通 PKIX。
4. 存在至少一条可用的安全 TLSA：严格 DANE 评估。任一记录满足“关联匹配 +
   该 Usage 的路径策略”即返回 `Decision{Method: ..., DANE: *Result}`；
   否则返回错误，并以 `errors.Join(ErrDowngradeBlocked, <底层错误>)` 标记，
   调用方必须中止握手，且不得再用系统信任锚重试。

典型降级攻击（测试 `TestAntiDowngradePinnedBindingBlocksWeakPKIXAnchor`）：
区域发布了钉住合法叶子/根的安全 TLSA，攻击者出示另一张由客户端普通信任池
（“弱信任锚”）信任的证书。该伪造链单独做 `dane.PKIXVerify` 完全合法，但
在 DANE 策略下因关联不匹配被 `ErrNoAssociationMatch` + `ErrDowngradeBlocked`
拒绝；`TestAntiDowngradeUnvalidatedInjectedBinding` 还覆盖了无 DNSSEC 状态的
注入 TLSA 被直接拒绝的场景。

## 快速使用

### 1. 解析并核验（推荐：自行管理 DNS/上下文）

```go
package main

import (
	"context"
	"crypto/x509"
	"log"

	dane "formal.local/w04-f7a0b3d236"
)

func verifyMailTLS(host string, port uint16, chain []*x509.Certificate, roots *x509.CertPool) error {
	owner := dane.TLSAOwnerName(host, port, "tcp") // 例如 _25._tcp.mail.example.com
	rs, err := dane.NewDNSResolver("127.0.0.1:53").FetchTLSA(context.Background(), owner)
	if err != nil {
		return err
	}
	decision, err := dane.Authenticate(rs, chain, dane.Options{
		Roots:      roots,        // nil 时 Usage 0/1 与 PKIX 路径使用系统根池
		ServerName: host,        // 传递 TLS 参考身份以执行名称核验
	})
	if err != nil {
		// 用 errors.Is 区分 ErrDNSSECNotValidated / ErrNoAssociationMatch /
		// ErrPKIXValidation / ErrDowngradeBlocked；握手必须中止。
		return err
	}
	log.Printf("DANE authenticated via %s", decision.Method)
	return nil
}
```

### 2. 接入 `crypto/tls` 握手回调

```go
fetcher := dane.NewDNSResolver("127.0.0.1:53")
owner := dane.TLSAOwnerName(host, 443, "tcp")

tlsConfig := &tls.Config{
	ServerName: host,
	// DANE-EE(3)/DANE-TA(2) 可能钉住私有 CA；标准库内置 PKIX 会在
	// VerifyConnection 之前先拒绝。设为 InsecureSkipVerify 后由本包执行
	// 完整策略；Usage 0/1 内部仍会做严格 PKIX 验证。
	InsecureSkipVerify: true,
	VerifyConnection:    dane.NewTLSVerifyConnection(fetcher, owner, dane.Options{ServerName: host}),
}
```

需要取消/超时控制时，先自行 `FetchTLSA(ctx, owner)`，再在
`tls.Config.VerifyConnection` 中调用 `dane.VerifyTLSConnection(rs, cs, opts)`
（它会自动继承 `cs.ServerName` 与 `cs.PeerCertificates`）。

## 测试

```sh
go test -count=1 ./...          # 全部单元测试
go test -race -count=1 ./...    # 竞态检测
go vet ./...                    # 静态检查
gofmt -l .                      # 格式检查（应无输出）
```

测试使用 `crypto/ecdsa` P-256 现场生成“根 → 中间 CA → 叶子”三级 PKI 与第二套
独立 PKI（共 32 个顶层测试、40+ 表驱动子用例，`-race` 通过），覆盖：

- 24 个 Usage/Selector/MatchingType 全组合正例（含每个绑定的目标证书、方法与
  PKIX 标记断言）；
- DANE-TA 根未下发的截断链（Exact 关联重建锚点）、SPKI 摘要钉根、记录顺序与
  不可用记录混排；
- Selector 精度（对完整证书取摘要不得匹配 SPKI 选择器）、关联篡改、摘要长度；
- DNSSEC 门控失败关闭、零可用记录的 RFC 常规 PKIX 回退、无记录 PKIX 基线；
- 三类防降级场景（DANE-EE / DANE-TA / PKIX-EE 钉住真实绑定，伪造链在普通
  信任池下合法仍被拒绝；无 DNSSEC 的注入绑定被拒绝）；
- `FetchAndAuthenticate` 与 `tls.ConnectionState`/`VerifyConnection` 集成；
- DNS 线协议查询编码、响应解析（含 AD/TC/RCODE、CNAME 跳过、压缩指针、
  畸形报文）以及基于 `net.Pipe` 的 UDP 交换、TC→TCP 回退、RCODE 错误、
  拨号错误路径（不依赖真实 socket，可在禁网沙箱中运行）。

## 源码结构

- `doc.go`：包文档与策略总览。
- `tlsa.go`：`Usage`/`Selector`/`MatchingType` 常量与字符串、`TLSA`/`RecordSet`、
  记录校验、关联计算与常量时间比对。
- `verify.go`：`Options`/`Result`/`Decision`、`Verify` DANE 引擎、
  `Authenticate` 防降级策略入口、PKIX 路径验证与四种 Usage 的目标选择/链构建。
- `handshake.go`：`TLSAOwnerName`（RFC 6698 §3）、`VerifyTLSConnection`、
  `FetchAndAuthenticate`、`NewTLSVerifyConnection`。
- `dns.go`：`TLSAFetcher` 接口、仅标准库的 `DNSResolver`（UDP/TCP、TLSA 解析、
  AD 位、压缩域名解码）与可注入 `DialContext` 测试接缝。
- `*_test.go`：上述全部单元测试与示例。

## 设计边界

- 本包实现握手层 DANE 核验策略与 TLSA 线协议编解码；完整 DNSSEC 链验证
  （RRSIG/DNSKEY/DS、信任锚）由 validating resolver 或调用方的 DNSSEC 模块
  承担，结果通过 `RecordSet.DNSSECSecure` 强制传入。这一边界使核验包保持
  零第三方依赖、可审计、可测试。
- 证书名称核验按 RFC 6698 §4 留给应用/TLS 层：`Options.ServerName` 非空时，
  PKIX-TA/PKIX-EE/DANE-TA 的路径校验附带 RFC 6125 名称检查；DANE-EE 因绑定
  确切证书而跳过名称检查（RFC 7671）。
- 本包不实现 SMTP 特有的 RFC 7672 投递策略（如 STARTTLS 强制、CNAME 展开的
  TLSA base domain 回退）；MTA 可在拿到 `Decision`/错误后自行实现投递策略。

## 任务原文

> 邮件传输代理与安全客户端在建立加密连接时，需要为连接握手层引入可导入的
> Go 语言 DANE（RFC 6698 / 7671）核验包。该安全机制以 DNSSEC 校验通过为
> 强制前提，依据 TLSA 记录的 Usage、Selector 与 MatchingType 组合策略精确
> 比对目标证书或公钥摘要，并在存在有效 TLSA 绑定时阻断回退到普通弱信任锚的
> 降级行为。交付仅依赖 Go 标准库的模块源码与覆盖各类策略组合及防降级场景的
> 单元测试。
