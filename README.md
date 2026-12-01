# OpenSSH 证书核验包

`certverify` 直接解析 OpenSSH v01 证书的原始线格式，不依赖
`golang.org/x/crypto/ssh`，并使用 Go 标准库独立验证 CA 签名和零信任授权策略。

## 支持范围

- 证书类型：`ssh-ed25519-cert-v01@openssh.com`、
  `ecdsa-sha2-nistp256-cert-v01@openssh.com`、
  `ssh-rsa-cert-v01@openssh.com`（同时兼容
  `rsa-sha2-256-cert-v01@openssh.com` 类型字符串）。
- CA 密钥：Ed25519、ECDSA P-256、RSA。
- CA 签名：Ed25519、ECDSA P-256，以及 RSA 的 `rsa-sha2-256` /
  `rsa-sha2-512`。`ssh-rsa`（SHA-1）会被拒绝。
- 关键选项：`source-address`、`force-command`、`verify-required`。
  未知关键选项 fail-closed。

## 使用

```go
cert, err := certverify.VerifyCertificate(rawBlob, certverify.VerifyOptions{
    ExpectedType: certverify.CertificateTypeUser,
    Principal:    "alice",
    Now:          time.Now(),
    MaxValidity:  24 * time.Hour,
    UserCAs:      []crypto.PublicKey{userCA},
    SourceAddress: "10.0.0.7",
})
if err != nil {
    // errors.Is can distinguish signature, trust, type, expiry,
    // principal, and critical-option failures.
}
_ = cert
```

`ParseCertificate` 只做严格线格式解析；`Certificate.Verify` 或
`VerifyCertificate` 再执行 CA 信任、签名和授权策略校验。`VerifyOptions` 中的
`TrustedCAs` 可按 `CertificateTypeUser` / `CertificateTypeHost` 配置 CA 列表，
`UserCAs`、`HostCAs` 是等价便捷字段。`valid_principals` 为空时始终拒绝；
该字段按 OpenSSH 规范解析为字符串内紧凑排列的多个 principal；证书中的
principal 必须与目标用户名或主机名逐字精确匹配。
