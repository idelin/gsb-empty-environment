为 TLS 客户端证书透明度（CT）安全校验组件实现可导入的 Go RFC 6962 SCT 与 Merkle 证明验证包（仅使用 Go 标准库、零第三方依赖，可嵌入 TLS 握手回调中调用）：
1. 按 RFC 6962 第 3.2 节解析二进制 SignedCertificateTimestamp（SCT：1B 版本 0、32B log_id、8B 毫秒大端 timestamp、2B 变长 extensions 与 DigitallySigned 签名），按规范拼接 certificate_timestamp 签名载荷（覆盖 X.509 与 Precertificate 条目类型），使用 ECDSA P-256/SHA-256 验证日志签名，拦截未知日志 ID、超前于允许时钟偏移的未来时间戳及签名域篡改。
2. 按 RFC 6962 第 2.1 与 2.1.1 节实现域分离 Merkle 树哈希（叶节点前缀 0x00、内部节点前缀 0x01）与包含证明（Audit Path）验证，从目标叶节点与审计路径重构根哈希并与已验签 STH（Signed Tree Head）比对，阻断叶/内节点混淆触发的二次原像伪造以及 leaf_index 越界或多余路径节点攻击。
3. 按 RFC 6962 第 2.1.2 节实现两代 STH 之间的一致性证明（Consistency Proof）校验，严格验证旧树（first）为新树（second）的不可变前缀，拦截恶意日志分叉（Split-View）、tree_size 倒退以及残缺或伪造的一致性路径。
提供完整的 go test -race 单元测试，覆盖 SCT 验签、Audit Path 包含证明重构、Consistency Proof 跨代一致性核验、叶/内节点前缀混淆攻击、日志分叉与未来时间戳拦截及并发安全。
