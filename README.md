# OpenPGP 离线验签组件

本模块为 Go 供应链网关提供原始字节级、无第三方依赖的 OpenPGP 数据包解码与严格验签实现。支持 RFC 4880 v4 公钥/签名格式及 RFC 9580 的 Ed25519 原生签名编码。

## 用法

```go
package main

import (
	"fmt"
	"time"

	openpgp "formal.local/w27-226093a513"
)

func verify(certBytes, artifact, detachedSignature []byte) error {
	cert, err := openpgp.ParseCertificate(certBytes)
	if err != nil {
		return err
	}
	// 离线网关应传入固定评估时间，而不是依赖本机时钟。
	return cert.VerifyDetached(artifact, detachedSignature, time.Now().UTC())
}

func verifyInline(certBytes, signedMessage []byte) error {
	cert, err := openpgp.ParseCertificate(certBytes)
	if err != nil {
		return err
	}
	literal, err := cert.VerifyMessage(signedMessage, time.Now().UTC())
	if err != nil {
		return err
	}
	fmt.Printf("verified %s (%d bytes)\n", literal.Filename, len(literal.Data))
	return nil
}
```

主要 API：

- `DecodePackets`：严格解析完整数据包流，支持新/旧包头、1/2/5 字节长度和 new-format partial body lengths。
- `ParseCertificate`：只做结构解析；`Certificate.Validate` 或任一 `Verify` 方法会认证绑定、吊销和有效期元数据。
- `ParseSignature` / `ParseSignatureBody`：解析单个 v4 Signature 包及精确分离的 Hashed/Unhashed 子包。
- `ParseLiteralData`：解析 Literal Data 包正文。
- `ParseSignedMessage`：仅接受 `Literal Data` 后紧跟一个 `Signature` 的两包布局。
- `VerifyDetached`、`VerifyDetachedSignature`、`VerifyMessage`：严格验证二进制签名。

## 安全约束

- Hashed 与 Unhashed 子包完全分离。签名创建时间、密钥有效期、Key Flags、吊销原因和 Issuer Fingerprint 只从 Hashed 区读取。
- 上述安全子包若仅出现在 Unhashed 区，签名会被拒绝；Unhashed 区中的重复伪造值不会覆盖 Hashed 声明。
- 任意 Hashed 或 Unhashed 未知子包设置 critical 位都会拒绝整条签名。
- RFC 4880 §5.2.4 摘要拼接包含 `0x04` 版本尾缀和大端 4 字节 Hashed 子包长度。
- v4 Ed25519 使用 RFC 9580 的 64 字节原生签名；旧 EdDSA/Ed25519Legacy 使用两个 MPI。
- 签名摘要仅接受 SHA-256 与 SHA-512。RFC 4880 规定 v4 密钥指纹本身为 SHA-1，该值仅用于 OpenPGP v4 身份匹配，不用于签名认证。
- 签名子钥必须具备由主钥签发的 subkey binding，以及由子钥签发的 primary-key cross-signature；缺失或无效即拒绝。
- 签名子钥必须具备 Hashed `Sign Data` Key Flag；仅加密子钥不能签发数据。
- 有效的密钥/子钥吊销签名和被选中密钥的过期时间会阻止验签。
- 内联消息必须恰好为 `Literal Data` + `Signature`；第二个 Literal Data 包、额外数据包、尾部明文或签名外字节一律拒绝。
- 不允许裸信任：调用方仍须通过独立的信任根/策略决定某个证书是否可信。

## 范围

- 仅解析 v4 Public-Key、Public-Subkey、User-ID、Literal Data 和 v4 Signature 包。
- 支持 Ed25519（算法 27）和 EdDSA/Ed25519Legacy（算法 22）。
- 不实现压缩包、加密包、One-Pass Signature、cleartext framework、证书信任网或指定吊销者（designated revoker）。
- `ParseCertificate` 一次只接受一个主钥证书；遇到第二个 Public-Key 包会拒绝。

## 验证

```sh
go test ./...
go vet ./...
```

测试通过手工构造原始字节覆盖：合法 detached/inline 签名、Unhashed 注入、未知 critical 子包、子钥/主钥吊销、过期密钥、加密子钥越权、缺失/错误 cross-signature、双 Literal Data 拼接、签名外载荷及截断/越界包头。
