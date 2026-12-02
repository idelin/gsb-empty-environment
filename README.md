受限工业物联网网关在设备入网阶段采用 RFC 9528 EDHOC（Ephemeral Diffie-Hellman Over COSE）建立轻量级双向认证与前向安全密钥。由于 EDHOC 报文直接以紧凑 CBOR 序列传输且不依赖完整 TLS 握手，若网关校验实现未严格执行确定性 CBOR（Deterministic CBOR）解析、未将初始提议的完整 `SUITES_I` 纳入转录哈希 `TH_2`，或允许在 `message_2`/`message_3` 中用非对应公钥的 `ID_CRED` 替换身份标识，网络中间人即可发动密码套件降级、未知密钥共享（UKS）或重放前序消息伪造设备身份。请为该 Go 物联网接入宿主编写一个可导入的零外部依赖 Go 包（仅使用 Go 标准库），实现 EDHOC 协议状态机、转录哈希验证与身份绑定核验。

必须严格实现的协议细节与安全不变量：
1. **紧凑确定性 CBOR 子集编解码（RFC 8949 §4.2）**：实现 EDHOC 所需的 CBOR 整数（正/负整数与 1 字节编码 `C_I`/`C_R`）、字节串、数组及 Map 解码器，强制校验最短整数编码、Map 键规范排序且无重复键、禁止不定长编码与尾随未消费字节；任何非规范 CBOR 编码均视为篡改并立即拒绝。
2. **`message_1` 密码套件协商与抗降级**：解析 `METHOD`（0–3 对应 `STAT`/`SIGN` 组合）、`SUITES_I`（单个整数或非空整数数组，其中最后一个元素为发起方选定套件 `selected_suite`）、`G_X`（临时公钥字节串）、`C_I`（连接标识）及可选 `EAD_1`。当响应方不支持 `selected_suite` 但支持 `SUITES_I` 中其他套件时，只能返回标准 EDHOC Error Message（携带 `SUITES_R`）；发起方重发 `message_1` 时必须核对 `SUITES_R` 与原始策略的交集，禁止攻击者伪造 Error Message 诱导降级到策略禁用套件。
3. **转录哈希链（`TH_2` / `TH_3` / `TH_4`）与 HKDF-Extract/Expand 域分离**：严格按 RFC 9528 §5 构造 `TH_2 = H(G_Y, C_R, H(message_1))`（或按规范含 `message_1` 完整原始 CBOR 序列哈希）、`TH_3 = H(TH_2, PLAINTEXT_2, CRED_R)`、`TH_4 = H(TH_3, PLAINTEXT_3, CRED_I)`，并通过 `EDHOC_KDF(PRK, label, context, length)`（CBOR 编码的 `info = [label, context, length]`）派生 `KEYSTREAM_2`、`K_3`/`IV_3`、`MAC_2`/`MAC_3` 与 `PRK_out`；底层 ECDH、AEAD 与签名验签支持使用标准库 `crypto/ecdh`/`crypto/aes`/`crypto/ecdsa`/`crypto/ed25519` 或调用方注入的密码套件接口。
4. **`ID_CRED` 与 `CRED` 强绑定及 `EAD` 关键扩展拦截**：解密 `CIPHERTEXT_2`/`CIPHERTEXT_3` 后，校验 `ID_CRED_R`/`ID_CRED_I`（如 `kid` 单字节整数或 `x5t` 哈希）能唯一映射到可信凭证库中的 `CRED_R`/`CRED_I`，且该凭证实际参与 `MAC_2`/`MAC_3` 与 `Signature_or_MAC` 的 `external_aad` 计算；遇到带负标签（Critical）的未知 `EAD`（External Authorization Data）条目必须按规范立即中止握手，不得静默忽略。

导出供宿主直接调用的 `Initiator`、`Responder`、`SuitePolicy`、`CredentialStore` 与 `TranscriptAudit` 结构，并配套覆盖全面对抗场景的 `go test` 单元测试，包括完整四消息握手成功、套件不支持触发协商重试、中间人篡改 `SUITES_I` 导致 `TH_2` / `MAC_2` 校验失败、替换 `ID_CRED_I` 触发 `MAC_3` 失败、非最短 CBOR 编码注入、未知关键 `EAD`（负标签）阻断以及连接标识 `C_I`/`C_R` 冲突检测。

---

## 实现说明

包名与导入路径为 `edhoc`（模块路径见 `go.mod`）。实现仅依赖 Go 标准库，并内置 RFC 9528 的四个基础密码套件（X25519/P-256、EdDSA/ES256、AES-CCM）。

### 消息与转录布局

- `message_1`：CBOR 序列 `METHOD, SUITES_I, G_X, C_I, EAD_1`，数组形式的 `SUITES_I` 以最后一个元素作为 `selected_suite`。
- `message_2`：最终 RFC 9528 形式，一个 `bstr` 包含 `G_Y || CIPHERTEXT_2`；`C_R` 位于加密的 `PLAINTEXT_2` 内。
- `message_3` / `message_4`：各为一个 `bstr` 密文。
- 最终 RFC 的 `TH_2 = H(G_Y, H(message_1))`。`C_R` 通过 `context_2` 与 `TH_3` 绑定；完整原始 `message_1`（含全部 `SUITES_I`）仍进入 `H(message_1)`，因此任何套件列表篡改都会改变 `TH_2`。
- `TH_3 = H(TH_2, PLAINTEXT_2, CRED_R)`，`TH_4 = H(TH_3, PLAINTEXT_3, CRED_I)`，元素按 CBOR 序列编码。

### 最小使用示例

```go
policy := edhoc.DefaultSuitePolicy()
store, _ := edhoc.NewCredentialStore(initiatorCred, responderCred)

initiator, _ := edhoc.NewInitiator(edhoc.InitiatorConfig{
    Policy: policy, Store: store,
    OwnCredentialID: initiatorCred.IDCred,
    CI: edhoc.CIDInt(7), Method: 0, OfferedSuites: []int{0},
})
responder, _ := edhoc.NewResponder(edhoc.ResponderConfig{
    Policy: policy, Store: store,
    OwnCredentialID: responderCred.IDCred,
    CR: edhoc.CIDInt(9),
})

m1, _ := initiator.Message1()
m2, _ := responder.HandleMessage1(m1) // 若返回 Error Message，可用 initiator.HandleError 处理并重试
m3, _ := initiator.HandleMessage2(m2)
m4, _ := responder.HandleMessage3(m3)
_ = initiator.HandleMessage4(m4)

audit := initiator.Audit()
suite, _ := edhoc.BuiltinSuite(0)
_ = audit.VerifyTranscript(suite)
```

`Credential` 的 `CRED` 必须是对端可信库中实际参与转录/签名输入的序列化凭证；`x5t` 标识会自动校验 `SHA-256(CRED)` 截断值。`TranscriptAudit.VerifyTranscript` 可独立复核 `TH_2` / `TH_3` / `TH_4` 链。

### 测试覆盖

`go test ./...` 覆盖完整四消息握手、四个内置套件、METHOD 0–3、套件协商重试、伪造降级 Error Message、`SUITES_I` 篡改、`ID_CRED_I` 替换导致 `MAC_3`/签名失败、RFC 3610 AES-CCM 已知向量、非规范 CBOR 注入、关键 EAD 阻断以及 `C_I`/`C_R` 冲突和重放状态检查。
