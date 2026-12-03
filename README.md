智能家居边缘网关与物联网控制器通过 CSA Matter 的 CASE 握手建立认证会话。多租户 Fabric 共存于同一网络时，若解析 Matter TLV 的 `Sigma1`/`Sigma2`/`Sigma3` 与操作证书链（RCAC -> ICAC -> NOC）未隔离 `Fabric ID`、忽略 `DestinationID` 校验或容忍非法节点 ID 与重复标签，攻击者便能持他方证书跨租户接入。为该网关宿主编写零第三方依赖的 C++17 CASE 状态机与证书核验库，ECDH/ECDSA/AES-128-CCM/HKDF 由调用方回调注入。

核心规则与安全不变量：
1. **严格 Matter TLV 编解码**：解析控制字节（TagControl、ElementType），支持 Anonymous/Context-Specific/CommonProfile 标签及整型、字节串、UTF-8、Structure、Array 与 `EndOfContainer (0x18)`；禁止同 Structure 重复 Context Tag，限制嵌套深度，拒绝未闭合容器与尾随字节。
2. **`Sigma1`/`Sigma2`/`Sigma3` 握手**：校验 `Sigma1` 32B `initiatorRandom`、`initiatorSessionId`、65B P-256 公钥及 `destinationId`（复算 `HMAC-SHA256(IPK, initiatorRandom || rootPubKey || fabricId_le64 || nodeId_le64)`）；`Sigma2` 以 ECDH、`IPK` 与 `SHA-256(Sigma1)` 派生 `S2K`，用 `"NCASE_Sigma2N"` 解密 `encrypted2` 并验签 `TBSData2`；`Sigma3` 以 `SHA-256(Sigma1 || Sigma2)` 派生 `S3K` 解密 `encrypted3` 验签 `TBSData3`，导出双向会话密钥。
3. **TLV 证书链与 Fabric 隔离**：解析 RCAC/ICAC/NOC 的 `sig-algo`（仅 ECDSA-SHA256）、2000 纪元有效期、`matter-fabric-id`（21）、`matter-node-id`（17）、`matter-case-auth-tag`（22，CAT）、`basic-constraints` 与 `key-usage`。强制 `fabric-id` 非零且整链一致，核验 `node-id` 合法区间且 CAT 不低于 ACL 下限。

配套 CMake 脚本与 C++17 单测，覆盖三步握手、跨 Fabric 拦截、非法 Node ID、`DestinationID` 篡改、TLV 重复标签与 CAT 降级。
