权威解析器前置网关与零信任递归 DNS 代理需要一个可导入解析器主程的仅依赖 Go 标准库 DNSSEC 离线验证包，直接处理原始 DNS Wire Format 响应报文（不借助第三方 DNS 库），校验信任链与否定存在证明，阻断缓存投毒、NSEC3 伪造覆盖及高迭代次数 CPU 耗尽攻击。实现须涵盖：1）安全解析原始 DNS 报文头、Question 与 Answer/Authority/Additional RR，完整支持标签压缩指针解引用并拦截指针自环、前向跳跃与总解压长度超 255 字节的恶意域名；2）实现 RFC 4034 规范化 RRset 排序与 RRSIG 签名输入重建（将域名转为小写未压缩线格式、按规范化 RDATA 字典序排列、检查 `Original TTL`、标签数 `Labels` 与通配符匹配、签发/过期时间采用 RFC 1982 32 位序列号回绕比较），使用 Go 标准库 `crypto/ecdsa`/`crypto/rsa`/`crypto/ed25519` 完成 `DS -> DNSKEY -> RRSIG` 链式验签并拒绝已弃用的弱算法（如 RSAMD5/DSA/SHA-1 策略禁用）；3）完整实现 RFC 5155 NSEC3 否定证明核验：支持迭代 SHA-1 哈希（含 `Iterations` 安全上限检查，依据 RFC 9276 拒绝高迭代 DoS 载荷），对 `NXDOMAIN` 严格验证 Closest Encloser 存在、Next Closer Name 被有效 NSEC3 区间覆盖（处理环形回绕）以及通配符 `*.closest_encloser` 被覆盖；对 `NODATA` 验证精确匹配 NSEC3 的 Type Bitmap 不含查询类型且非 CNAME；4）提供完备 Go 单元测试覆盖压缩指针死循环拦截、规范化排序与 RRSIG 验签、32 位时间回绕、`NXDOMAIN`/`NODATA` NSEC3 环形区间证明与缺失通配符覆盖的伪造拦截。

## 实现位置

- `dnssec/message.go`：DNS Wire 报文、Question/RR 与压缩指针安全解析。
- `dnssec/name.go`：线格式域名、规范化小写、标签边界与通配符匹配。
- `dnssec/records.go`：`DNSKEY`、`DS`、`RRSIG` 解析、Key Tag 与 DS 摘要。
- `dnssec/canonical.go`：RFC 4034 规范化 RDATA、RRset 排序和签名输入重建。
- `dnssec/crypto.go`：算法策略与 RSA/ECDSA/Ed25519 验签。
- `dnssec/time.go`：RFC 1982 32 位序列号回绕时间判断。
- `dnssec/nsec3.go`：RFC 5155 NSEC3 哈希、位图、环形区间和否定证明。
- `dnssec/verify.go`：`DS -> DNSKEY -> RRSIG` 信任链与响应级 `NXDOMAIN`/`NODATA` 验证。

## 快速使用

```go
import "formal.local/w02-c1689ffb0b/dnssec"

anchor, err := dnssec.DSAnchorFromRR(dsRR)
if err != nil {
    return err
}
verifier := dnssec.NewVerifier(anchor).WithNow(time.Now())
report, err := verifier.VerifyRaw(rawDNSResponse, nil)
if err != nil || !report.Secure {
    // 验证失败时必须 fail closed，不得使用该响应进行缓存或解析。
}
```

低层证明也可直接调用 `dnssec.VerifyNXDOMAINProof`、`dnssec.VerifyNODATAProof` 和 `dnssec.VerifyRRSIG`。默认 NSEC3 迭代上限为 100，可通过 `WithMaxNSEC3Iterations` 按部署策略收紧或调整；默认仅允许 RSA-SHA256/SHA512、ECDSA P-256/P-384 与 Ed25519。

## 测试

```sh
go test ./...
go test -race ./...
go vet ./...
```
