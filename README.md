# dnssec

零外部依赖的 Go DNSSEC 否定应答验证库。包直接实现 RFC 1035 名称/报文解析、
RFC 5155 NSEC3 哈希与认证否定存在性（Authenticated Denial of Existence）。

主要能力：

- 严格解码 DNS 压缩名称：校验 63 字节标签上限、255 字节域名上限，拒绝前向、
  越界、自引用和循环压缩指针。
- 解析并回写 `A`、`AAAA`、`CNAME`、`NS`、`DS`、`SOA`、`RRSIG`、`NSEC3`
  记录，保留原始 RDATA；回写 DNS 报文时自动进行名称压缩。
- 实现 `HashAlg=1` 的 SHA-1 NSEC3 哈希（含盐和迭代次数），默认拒绝超过
  2500 次的迭代，支持扩展十六进制 Base32（无填充）编解码。
- 校验 NSEC3 参数一致性、Type Bit Maps 窗口顺序与长度、环形区间覆盖，
  包括 `owner > next` 的绕回区间和 `owner == next` 的单记录环。
- 提供 `NXDOMAIN`、`NODATA`、未签名委派和通配符展开四类证明校验。
  Opt-Out 只可为未签名委派放行；覆盖普通 `NXDOMAIN` 的 Next Closer 时会被拒绝。

## 快速使用

```go
package main

import (
	"fmt"

	"prescreen.local/ps-99d5418b3b"
)

func main() {
	wire := getDNSSECResponse()

	msg, err := dnssec.ParseMessage(wire)
	if err != nil {
		panic(err)
	}
	records, err := msg.NSEC3Records()
	if err != nil {
		panic(err)
	}

	proof, err := dnssec.ValidateNXDOMAIN("missing.example.com", records)
	if err != nil {
		panic(err)
	}
	fmt.Println(proof.ClosestEncloser, proof.NextCloser, proof.Wildcard)
}
```

`getDNSSECResponse` 为调用方取得的数据，示例中省略。

## 哈希与区间

```go
hash, err := dnssec.NSEC3Hash("www.example.com", []byte{0xaa, 0xbb}, 12)
// hash 为 20 字节 SHA-1 摘要。
owner := dnssec.EncodeBase32Hex(hash)

covered := dnssec.NSEC3Covers(ownerHash, nextHash, targetHash)
```

`NSEC3Hash(name, salt, iterations)` 使用默认迭代上限。需要自定义策略时使用
`HashNSEC3` 或 `NSEC3HashWithAlgorithm` 并显式传入上限。

## 四类证明

- `ValidateNXDOMAIN(qname, records)`：要求 Closest Encloser 精确匹配、
  Next Closer 被覆盖、`*.<closest_encloser>` 被覆盖。
- `ValidateNODATA(qname, qtype, records)`：要求 `qname` 精确匹配，且位图不含
  `qtype`/`CNAME`；空位图同时视为 ENT。
- `ValidateUnsignedDelegation(qname, records)`：要求覆盖 Next Closer 的 NSEC3
  带 `Opt-Out`。
- `ValidateWildcardExpansion(qname, qtype, records)`：要求直接名称不存在，
  且 `*.<closest_encloser>` 精确匹配并包含 `qtype` 或 `CNAME`。

其余公开原语包括 `ParseNSEC3`、`NSEC3RecordsFromRRs`、`NewNSEC3Set`、
`ProveClosestEncloser` 和 `CanonicalNames`。

本包负责 DNS 线格式与 NSEC3 否定证明本身；RRSIG 的密码学验签、信任锚和
DS/DNSKEY 信任链应由调用方的 DNSSEC 验证流程完成（RRSIG 已提供线格式解析字段）。

## 验证

```sh
go test ./...
go test -race ./...
```

测试包含 RFC 5155 附录哈希向量、真实压缩 DNS 报文、完整 NSEC3 环、绕回区间、
单记录环、Opt-Out 边界，以及删除必要证明后拒绝伪造 `NXDOMAIN` 的场景。
