TLS 客户端安全策略模块与证书透明度监控服务需要引入一套可导入的纯 Go 标准库 Certificate Transparency（RFC 6962）离线核验包（无外部依赖），直接解析 TLS/X.509 扩展中的二进制 `SignedCertificateTimestampList` 与 Merkle 树证明，阻断伪造 SCT、日志分叉（Split-View）及 Merkle 第二原像攻击。实现要求：1）解析 TLS 线格式 `SignedCertificateTimestampList` 与每条 `SignedCertificateTimestamp`（v1：`log_id` 32 字节、`timestamp` 64 位毫秒、`extensions`、`digitally-signed` 算法与签名），同时支持针对 `x509_entry` 与 `precert_entry` 重建签名载荷（对 `precert_entry` 须从 X.509 TBSCertificate 原始 DER 中精确剥离 CT Poison 扩展 `1.3.6.1.4.1.11129.2.4.3` 与 SCT List 扩展 `1.3.6.1.4.1.11129.2.4.2` 后重编码，再拼接 `issuer_key_hash`），并使用标准库 ECDSA/RSA 验签，同时校对多运营商日志策略（至少命中 2 个不同运营商的受信任日志且时间戳不晚于当前时钟偏移）；2）严格实现 RFC 6962 Merkle Tree 域分离哈希（叶节点 `SHA256(0x00 || leaf)`、内部节点 `SHA256(0x01 || left || right)`，彻底阻断内部节点伪装为叶节点的第二原像攻击），实现 Merkle Audit Path（Inclusion Proof）验证算法，校验 `leaf_index < tree_size`、证明路径长度与二进制分解精确匹配、无多余哈希节；3）完整实现 RFC 6962 Section 2.1.4 Merkle Consistency Proof 验证算法，核对旧树 `first` 与新树 `second`（`0 < first <= second`）的 Signed Tree Head（STH）仅追加单调一致，拦截任意历史条目被篡改或日志对不同观察者呈现分叉视图；4）Go 单元测试需覆盖 `precert_entry` 扩展剥离与 SCT 验签、单一运营商策略不满足拒绝、Audit Path 与 Consistency Proof 全边界（2 的幂与非 2 的幂树大小）及伪造内部节点第二原像拦截。

## 实现说明

本仓库提供可直接导入的根包 `ct`（模块路径
`formal.local/w02-f9da6da363`），仅使用 Go 标准库。

- `ParseSCTList` / `ParseSCT`：严格解析 TLS `SignedCertificateTimestampList`
  与 v1 SCT；长度不匹配、尾随字节和未知版本均会拒绝。
- `ParseSCTListFromCertificate` / `ParseSCTListFromDER`：从 X.509 的
  SCT List 扩展读取二进制列表。
- `NewX509Entry` / `NewPrecertEntry`：重建签名载荷。`precert_entry` 会从
  TBSCertificate 中逐项移除 CT Poison 与 SCT List 扩展并重新编码，保留
  其他字段和扩展的原始 DER。
- `VerifySCTList`：按 `x509_entry` 或 `precert_entry` 使用标准库
  ECDSA/RSA 验签，只统计来自受信任日志、签名有效且时间戳满足
  `Now + MaxFutureSkew` 的 SCT；默认要求至少 2 个不同运营商。
- `MerkleTreeHash` / `HashLeaf` / `HashNode`：实现 RFC 6962 域分离哈希。
- `VerifyInclusion` / `VerifyInclusionHash`：校验索引范围、精确路径长度
  和 audit path，拒绝缺失或多余节点。
- `VerifyConsistency` / `VerifyTreeHeadConsistency`：完整实现 RFC 6962
  Section 2.1.4 一致性证明，并同时约束旧树根、新树根和树大小。

示例：

```go
scts, err := ct.ParseSCTList(extensionValue)
entry := ct.NewPrecertEntry(precertDER,
    ct.IssuerKeyHashFromCertificate(issuerCert))
result, err := ct.VerifySCTList(scts, entry, ct.Policy{
    Logs: trustedLogs,
    Now:  time.Now(),
})

root := ct.MerkleTreeHash(leaves)
if err := ct.VerifyInclusion(index, treeSize, leaf, auditPath, root); err != nil {
    // reject the proof
}
if err := ct.VerifyConsistency(oldSize, newSize,
    consistencyPath, oldRoot, newRoot); err != nil {
    // reject split-view / history rewrite
}
```

运行测试：

```sh
go test ./...
go vet ./...
```
