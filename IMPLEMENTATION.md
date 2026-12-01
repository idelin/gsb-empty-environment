# BGPsec + RPKI ROA 联合核验包

根包 `bgpsec`（模块 `formal.local/w02-463ff604c2`），纯 Go 标准库实现，无第三方依赖，面向边界路由器控制面在 BGP-4 路由注入 RIB 前的核验场景。

## 代码结构

- `update.go` — BGP-4 UPDATE 原始帧解析：16 字节 Marker、Length/Type、Withdrawn Routes、Path Attributes 通用 TLV（含 Extended Length）、传统 `AS_PATH`（2/4 字节 ASN）、`MP_REACH_NLRI`（AFI/SAFI/NextHop/IPv4·IPv6 前缀）与 UPDATE 体传统 IPv4 NLRI。
- `bgpsec.go` — RFC 8205 Figures 4–7 的 `BGPsec_Path`（类型码 33，可选非传递，标志 `0x80`）严格编解码：
  - `Secure_Path Length`（2 字节，值为含自身的整段长度 = `2 + 6N`）；
  - 每段 `Secure_Path Segment` 6 字节，线序 `pCount(1) | Flags(1) | AS Number(4, BE)`；Flags 的最高位 `0x80` 为 Confed_Segment；
  - `Signature_Block`：`Length(2, 含自身) | Algorithm Suite ID(1, 1=ECDSA P-256/SHA-256) | Signature_Segment...`；
  - `Signature_Segment`：`SKI[20] | Signature Length(2) | Signature`，签名为 DER 编码 ECDSA-Sig-Value（RFC 8208）。
  - 每个 Signature_Block 的签名段数必须等于 Secure_Path 段数，否则 `CodeCountMismatch`。
- `tbs.go` — `BuildToBeSigned` 精确构造 RFC 8205 Figure 8 / §4.2 的 `to_be_signed`：`Target ASN(4) || 当前跳→起源的 Secure_Path 段（6B 各段，线序）|| Algo ID(1) || AFI(2) || SAFI(1) || NLRI 长度(1, bits) || NLRI 前缀(ceil(bits/8)，尾零)`。
- `verify.go` — 核验流水线 `VerifyRaw`/`Verify` 与守护入口 `Guard.Check`：
  - 同时携带 `AS_PATH`(2) 与 `BGPsec_Path`(33) → `CodeMixedPath`（RFC 8205 禁止混用）；
  - 结构策略：保留 Flags 位非零 → `CodeInvalidFlags`；外部对等体携带 Confed 标志 → `CodeConfedFlag`；最新段（线序 0，即直连发送方）`pCount=0` 且 ASN 不在授权路由服务器集合 → `CodeZeroPCount`；路径含本端 AS 或 ASN 重复 → `CodeASLoop`；
  - 逐块逐跳：`i=0` 的 Target 为本端 `LocalASN`，`i>0` 的 Target 为 `Segments[i-1].ASN`，覆盖段为 `Segments[i:]`；按 SKI 从 `KeyStore` 取 P-256 公钥，`crypto/sha256` + `crypto/ecdsa.VerifyASN1` 验证全部签名；缺密钥 `CodeNoKey`、验签失败 `CodeBadSignature`、未知算法套 `CodeUnknownAlgo`；
  - ROA：`ROATable.Check` 按 RFC 6811 输出 `Valid/Invalid/NotFound`；只要配置了 `ROAs` 表，默认即对 Invalid（起源 AS 不符或前缀长度超过 `maxLength`）返回 `CodeROAInvalid` 阻断；设置 `ROAAdvisory: true` 可改为仅上报；`RejectROANotFound: true` 可连 NotFound 一起拒绝；
  - 严格降级：`Options.Strict` 且 `PeerASN` 属于 `KnownBGPSECPeers` 时，无 `BGPsec_Path` 的有路由内容 UPDATE → `CodeDowngrade`。
- `der.go` — 手写严格 DER 读取器（拒绝不定长、非最小长度、越界与尾随字节）与编码助手。
- `roa.go` — `ParseROA` 解析 `RouteOriginAttestation`（RFC 6482：`version [0] EXPLICIT`、`asID`、`ipAddrBlocks` → `IPAddressFamily`（AFI `00 01`/`00 02`）→ `IPAddress`（`addressPrefix BIT STRING` + `prefixLength`=maxLength））；`EncodeROA` 用于测试/工具；`ROATable.AddROA` 便捷录入。
- `builder.go` — `GenerateP256Key`、`BuildBGPsecUpdate`（按签名时间序模拟每跳 Target/后缀并签名）、`BuildPlainUpdate`、属性/报文与 ROA DER 编码助手。
- `errors.go` — 稳定拒绝码 `RejectCode` 与 `*RejectError`（可用 `CodeFromError` 断言）。

## 快速使用

```go
keys := bgpsec.MemoryKeyStore{}
keys.Put(pubPeer)
keys.Put(pubOrigin)
roas := bgpsec.NewROATable()
roas.AddROA(64496, "192.0.2.0/24", 24)

guard := bgpsec.NewGuard(bgpsec.Options{
    LocalASN:          65000,      // 本路由器 AS（首跳 Target、环路锚点）
    PeerASN:           64500,      // 收到报文的直连对等体 AS
    Strict:            true,        // 开启降级剥离检测等硬策略
    Keys:              keys,        // SKI -> ECDSA P-256 公钥（可接 RPKI 路由器证书）
    ROAs:              roas,       // 已验证 ROA 集合（配置后默认阻断 Invalid）
    // ROAAdvisory: false,         // 设为 true 则 ROA 仅上报不阻断
    KnownBGPSECPeers:  map[uint32]bool{64500: true},
    ZeroPCountAllowedASNs: map[uint32]bool{}, // 授权路由服务器
})

report, err := guard.Check(rawBGPUpdate)
if err != nil {
    switch bgpsec.CodeFromError(err) {
    case bgpsec.CodeBadSignature, bgpsec.CodeMixedPath, bgpsec.CodeCountMismatch,
         bgpsec.CodeROAInvalid, bgpsec.CodeDowngrade, bgpsec.CodeASLoop:
        // 阻断，不注入 RIB
    }
}
```

## 测试

```sh
go vet ./...
go test ./... -count=1
```

27 个顶层测试覆盖任务要求的四类场景及更多：

- 多跳 BGPsec 完整验签：三跳独立 P-256 密钥全链路通过（`TestMultiHopBGPsecFullVerification`），IPv6 `MP_REACH_NLRI` 两跳（`TestMultiHopIPv6MPReach`），双 Signature_Block（`TestTwoSignatureBlocks`），黄金 `to_be_signed` 字节向量（`TestBuildToBeSignedGolden`）。
- 中间 AS 剥离篡改：删除中间段及其签名 → `CodeBadSignature`（`TestMiddleASStrippingIntercepted`）；只删段保留签名 → `CodeCountMismatch`。
- 子前缀超 ROA `maxLength`：`192.0.2.0/24 max24` 下 `/25` 判定 Invalid，端到端 Guard 返回 `CodeROAInvalid`（`TestROAMaxLengthSubPrefixHijack`、`TestGuardROAHijackEndToEnd`）。
- 混用 `AS_PATH` 与 `BGPsec_Path` → `CodeMixedPath`（`TestMixedASPathAndBGPsecRejected`）。
- 严格模式已知 BGPsec 对等体剥离降级 → `CodeDowngrade`（`TestDowngradeStrippedBGPsecPeer`）。
- 另含 pCount=0 授权/未授权、Confederation 边界与保留位、AS 环路、签名/NLRI 篡改、未知 SKI、严格 DER 畸形、原始帧畸形、Withdrawn/MP_REACH 解析与外部包 API 冒烟。
