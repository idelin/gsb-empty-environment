SSH 堡垒机后端认证服务需要一个零第三方依赖的 Go 可导入包，依据 OpenSSH PROTOCOL.u2f 规范解析并验证硬件安全密钥类型 sk-ssh-ed25519@openssh.com 与 sk-ecdsa-sha2-nistp256@openssh.com 的公钥及用户认证签名。包需按 SSH 大端 uint32 长度前缀线格式编解码公钥（含密钥类型、原始公钥材料与 application 字符串）和签名帧（含类型、内层签名、1 字节 authenticator flags 与 4 字节大端 signature counter），重构真实待签摘要 SHA256(application) || flags || counter || SHA256(message) 并调用 Go 标准库完成 Ed25519 或 P-256 验签。策略层须校验 application 与服务端策略白名单一致、强制检查 UP（0x01）及按需检查 UV（0x04）标志位，并持久化校验每把密钥的 counter 严格递增以识别克隆密钥或重放攻击，拒绝尾部多余字节与截断帧。交付 Go 包与单元测试，覆盖两种算法验签、策略标志缺失及计数器回退阻断。

---

## 交付实现：`skverify` 包

本目录即 Go module `formal.local/w08-9acfa98e84`，根目录包 `skverify` 为零第三方依赖（仅 Go 标准库）的可导入包，完整实现上述 PROTOCOL.u2f 要求。

**文件组成**
- `doc.go`：包级协议说明与线格式文档。
- `wire.go`：SSH 大端 uint32 长度前缀严格编解码；`PublicKey`、`SignatureFrame` 的 `Parse*`/`MarshalSSH`，ECDSA 内层 SSH 签名（`ecdsa-sha2-nistp256` + mpint r/s）编解码；截断与尾部字节拒绝。
- `verify.go`：`SignedChallengeData` 重构 `SHA256(application) || flags || uint32-be(counter) || SHA256(message)`（69 字节），`VerifySignature` 用 `crypto/ed25519` 直验、用 `crypto/ecdsa` P-256 验 `SHA256(挑战数据)`；另含 `KeyID` 与 OpenSSH 风格 `FingerprintSHA256`。
- `counter.go`：`CounterStore` 接口、并发安全的 `MemoryCounterStore` 与 JSON 原子落盘的 `FileCounterStore`。
- `policy.go`：`Policy` 白名单精确匹配、强制 UP(0x01)、`RequireUV` 开启时校验 UV(0x04)、按密钥 `KeyID` 持久化 counter 严格递增（`counter <= last` 即 `ErrCounterReplay`），验签通过后才落盘。
- `skverify_test.go`、`example_test.go`：单元测试与可运行示例。

**用法摘要**

```go
policy := skverify.NewPolicy(
    []string{"ssh:bastion.example.com"}, // 服务端 application 白名单（精确匹配）
    skverify.NewFileCounterStore("/var/lib/skverify/counters.json"),
).WithRequireUV() // 如需 PIN/生物识别强制 UV

result, err := policy.VerifyBlobs(publicKeyBlob, signatureFrameBlob, sshAuthChallengeMessage)
```

其中 `publicKeyBlob` 为 SSH 公钥线格式（authorized_keys 行 base64 解码后的内容），`signatureFrameBlob` 为 PROTOCOL.u2f 签名帧，`message` 为 SSH 用户认证中被签名的挑战字节。

**验证**
- `go test ./... -count=1`：全部测试通过，覆盖两种算法往返验签、OpenSSL 独立产出的 P-256 黄金向量、与 `/usr/bin/ssh-keygen`（OpenSSH 10.5）一致的公钥解析与指纹、白名单/UP/UV 策略缺失、内存与文件持久化的计数器回退阻断、截断/尾部/畸形帧拒绝。
- `go test . -race`：竞态检测通过；`go vet ./...` 与 `gofmt` 干净。
- 另经 Node.js `crypto` 独立实现同规范生成的 Ed25519/P-256 帧，被本包 `Policy.VerifyBlobs` 成功验证（跨运行时互操作）。
