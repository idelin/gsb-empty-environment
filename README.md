# OCPP 2.0.1 CSMS 安全核验包

`csmssecurity` 是面向新能源汽车充电站接入网关的 Go 安全核验包，仅依赖 Go
标准库。

导入路径：

```go
import "formal.local/w04-00e2b84dd4/csmssecurity"
```

## 能力边界

- `NegotiateTransport` 只接受 OCPP 2.0.1 WebSocket 子协议、TLS 1.2+ 和
  AEAD 密码套件。Security Profile 2 使用恒定时间校验的 Basic 凭据；
  Security Profile 3 强制验证设备证书链和站点身份。证书无效时不会回退
  到 Basic 认证，避免协商降级。
- `CredentialRecord` 使用 PBKDF2-HMAC-SHA256 和随机盐保存 Basic 凭据，摘要
  同时绑定站点与用户名。`CredentialStore` 对缺失账号执行相同的哈希工作量，
  降低账号枚举的时序泄漏。
- `CertificateAuthority` 只从已验签 CSR 签发客户端认证证书；CSR 的
  Common Name 必须与设备身份一致。`CertificateManager` 实现
  `unprovisioned -> issued -> active`、重叠轮换、取消、完成和终态撤销，
  非法迁移不会修改状态。
- 轮换要求设备使用当前私钥对一次性挑战、旧证书序列号和新公钥签名。完成后
  旧证书不再是活动凭据，网关应调用 `VerifyActiveCertificate` 拒绝已替换或
  已撤销的证书。
- 离线计费记录使用 Ed25519 签名，并以“字段规范编码 + 上一记录全量摘要”构成
  签名链。`OfflineVerifier` 严格检查序列连续性、前序哈希、设备密钥和重放水位；
  整批记录全部通过后才持久化新的链头。

## 接入示例

传输协商：

```go
store := csmssecurity.NewCredentialStore()
record, err := csmssecurity.NewCredentialRecord("CP-001", "operator", "password")
if err != nil {
    return err
}
if err := store.Add(record); err != nil {
    return err
}

policy := csmssecurity.DefaultTransportPolicy()
policy.MinProfile = csmssecurity.Profile3
policy.ClientRoots = clientCAPool
policy.ActiveCertificateVerifier = certificateManager
decision, err := csmssecurity.NegotiateTransport(policy, csmssecurity.TransportRequest{
    StationID:     "CP-001",
    Subprotocols:  []string{csmssecurity.OCPP201Subprotocol},
    TLS:           connectionState,
    Authorization: basicHeader,
})
```

离线账本：

```go
registry := csmssecurity.NewDeviceKeyRegistry()
if err := registry.Register("CP-001", devicePublicKey); err != nil {
    return err
}
verifier, err := csmssecurity.NewOfflineVerifier(registry, durableReplayStore)
if err != nil {
    return err
}
head, err := verifier.VerifyBatch(records)
```

`ReplayStore` 由生产环境实现为持久化事务存储。多网关实例部署应将 `Save`
实现为对已读取链头的 compare-and-swap。

## 验证

```sh
go test ./csmssecurity
go test -race ./csmssecurity
go vet ./csmssecurity
```
