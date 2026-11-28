# NSEC3

零外部依赖的 Go RFC 5155 NSEC3 实现。包内仅使用标准库 `crypto/sha1`，并自带 RFC 4648 Base32Hex 编解码。适用于 DNS 解析器验证路径和权威区签名引擎。

## 能力

- RFC 5155 §5 域名规范化：标签小写、无压缩 wire format、转义标签、255 字节上限。
- 迭代 SHA-1 `IH(salt, x, k)`、Base32Hex `0-9A-V` 无填充编码。
- 默认 150 次迭代上限，可由调用方设置更严格或显式放宽的上限，避免验证器 CPU 放大。
- 严格 RFC 4034 Type Bit Maps：窗口升序、单窗口 1..32 字节、禁止尾随零字节、高位在先。
- NSEC3 与 NSEC3PARAM RDATA 编解码，拒绝保留标志位、错误哈希长度、越界迭代次数和畸形位图。
- 权威区链构建：自动补齐 ENT、识别通配符/委托/DS、Opt-Out 下省略未签名委托及其纯派生 ENT、按二进制哈希排序并首尾回绕闭合。
- 四类否定证明：`NXDOMAIN`、`NODATA`（精确匹配或 Opt-Out 未签名委托）、通配符正回答、通配符 `NODATA`。
- 防止通配符劫持：精确匹配或覆盖 `Next Closer` 失败时，不会接受通配符扩展或伪造 `NXDOMAIN`。

## 快速使用

```go
package main

import (
	"fmt"

	"prescreen.local/ps-3f073ce3c2"
)

func main() {
	salt := []byte{0xaa, 0xbb, 0xcc, 0xdd}

	zone, err := nsec3.BuildZone("example", []nsec3.RRset{
		{Name: "example", Types: []uint16{nsec3.TypeSOA, nsec3.TypeNS, nsec3.TypeDNSKEY, nsec3.TypeNSEC3PARAM}},
		{Name: "www.example", Types: []uint16{nsec3.TypeA}},
		{Name: "a.b.example", Types: []uint16{nsec3.TypeA}}, // b.example ENT 自动补齐
		{Name: "*.example", Types: []uint16{nsec3.TypeA}},
	}, nsec3.NSEC3Params{Salt: salt, Iterations: 12}, false)
	if err != nil {
		panic(err)
	}

	proof, err := zone.VerifyNXDOMAIN("missing.example")
	if err != nil {
		panic(err)
	}
	fmt.Println(proof.ClosestEncloser, proof.NextCloser, proof.Wildcard)
}
```

也可以直接使用低层 API：

```go
records := zone.NSEC3Records()
v, err := nsec3.NewVerifier(zone.Apex, zone.Params, records)
if err != nil {
	panic(err)
}

nodata, err := v.VerifyNODATA("www.example", nsec3.TypeAAAA)
wildcardAnswer, err := v.VerifyWildcardAnswer("foo.example", nsec3.TypeA)
wildcardNODATA, err := v.VerifyWildcardNODATA("foo.example", nsec3.TypeAAAA)
_, _, _ = nodata, wildcardAnswer, wildcardNODATA
```

构建 Opt-Out 区时传入 `true`：

```go
zone, err := nsec3.BuildZone("example", rrsets, params, true)
// 未签名委托及其纯派生 ENT 不进入 NSEC3 链；Secure delegation 的 NS+DS 保留。
proof, err := zone.VerifyNODATA("unsigned-delegation.example", nsec3.TypeDS)
```

## 验证语义

- `VerifyNXDOMAIN` 必须同时获得：最近存在的祖先名精确 NSEC3、`NextCloser` 覆盖记录、`*.ClosestEncloser` 覆盖记录。QNAME 已存在、通配符已存在或已知未签名委托均拒绝。
- `VerifyNODATA` 的精确记录必须不含 `QTYPE` 和 `CNAME`。非顶点 `NS` 的普通类型查询按 referral 拒绝；`DS` 查询可使用精确记录或 Opt-Out 覆盖记录。
- `VerifyWildcardAnswer` 验证 `NextCloser` 不存在；若响应还提供通配符精确 NSEC3，则额外检查其位图含 `QTYPE` 或 `CNAME`。上游验证器也可直接使用 `VerifyWildcardExpansion`，由通配符 RRset 的 RRSIG 证明其存在。
- `VerifyWildcardNODATA` 同时要求 `NextCloser` 覆盖和通配符精确记录，且位图不含 `QTYPE` 与 `CNAME`。
- `VerifyDenial` 按协议顺序自动分类 `NODATA`、通配符正回答、通配符 `NODATA` 和 `NXDOMAIN`。

## 安全边界

- 本包只验证 NSEC3 的哈希链证据，不验证 RRSIG；调用方必须先验证 NSEC3 RRset 和源 RRset 的签名。
- Opt-Out 会天然弱化“不存在”和“未签名委托”的区分。构建器会保留未签名委托元数据供 `Zone` 验证器使用；手工构造 `NewVerifier` 时可通过 `VerifierOptions.UnsignedDelegations` 提供该上下文。
- 迭代次数默认按 RFC 5155 验证器最低能力限制为 150。需要签名旧区时可通过 `HashNameWithLimit`、`ZoneOptions.MaxIterations` 或 `VerifierOptions.MaxIterations` 明确放宽。
- 构建器假定输入是权威数据。委托点以下的子区数据/glue 会被忽略；通配符以普通 owner name 输入，例如 `*.example`。

## 测试

```sh
go test ./...
go vet ./...
```

测试包含 RFC 5155 已知哈希向量、首尾回绕、ENT/Opt-Out、通配符劫持拒绝、跨窗口 Type Bit Map 与 RDATA 畸形输入。
