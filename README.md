为内部递归解析器实现可导入的 Go DNS 线协议编解码与 RFC 2308/1035 缓存引擎包（零外部依赖）。线协议部分须严格解析与序列化 DNS 报文，处理名称压缩指针（检测向前指针、自环与多层循环指针、越界偏移、单标签 >63 字节及总名 >255 字节，构造时正确执行压缩且大小写不敏感匹配但保留原始大小写）。缓存引擎按 (QNAME, QTYPE, QCLASS) 维护正向记录与 SOA 驱动的负缓存（NXDOMAIN 与 NODATA），负缓存 TTL 严格取 min(SOA.TTL, SOA.MINIMUM)；查询时自动追踪多层 CNAME 链（检测环路与最大跳数上限并合并各跳最小剩余 TTL），并在不同查询共享中间 CNAME 时按 RFC 2181 信任等级（Bailiwick 校验，丢弃越界 Glue/Additional 记录防止缓存投毒）更新缓存。支持并发请求合并（Singleflight）避免缓存击穿。通过单元测试覆盖指针环路攻击、大小写保留、NXDOMAIN/NODATA 负缓存过期、CNAME 环路与越界 Glue 丢弃。

## 包结构

模块 `prescreen.local/ps-8a502055a8`（Go 1.22，`go.mod` 无任何 require，仅依赖标准库）。

- `dnsmsg` — RFC 1035 线协议编解码。
  - `Parse([]byte) (*Message, error)`：严格解析，所有名称、RData、节计数均校验。
  - `Message.Pack()` / `PackNoCompress()`：序列化，默认启用名称压缩。
  - 名称以展示形式存储，根域为 `.`，原始大小写始终保留，比较按 RFC 4343 大小写不敏感。
  - 压缩指针防护：前向指针、自环、多层循环（已访问偏移集合）、越界偏移、保留标签类型、
    单标签 >63 字节、名称总长 >255 字节、截断报文均返回具名错误哨兵。
  - 内置 A/AAAA/CNAME/NS/PTR/SOA/MX/TXT/SRV 记录，未知类型以 `Raw` 原样保留。
- `dnscache` — RFC 1035/2308 递归缓存。
  - 键为 `(QNAME, QTYPE, QCLASS)`，名称归一化为小写但记录保留原始大小写。
  - 正向记录带绝对过期时间；负缓存区分 NXDOMAIN（名字级，覆盖所有 QTYPE）与
    NODATA（类型级），TTL 严格取 `min(SOA 记录 TTL, SOA.MINIMUM)`，无 SOA 时回退到可配置默认值。
  - `Lookup` 自动追踪 CNAME 链，检测环路与 `maxCNAMEHops`（16）上限，并返回全链最小剩余 TTL。
  - RFC 2181 信任等级：Answer 仅接受沿 CNAME 链可达的记录，Authority/Additional 经
    Bailiwick 校验，越界 Glue 丢弃并在 `Report.RejectedGlue` 计数，防止缓存投毒。
  - `Get` 通过内置 singleflight `Group` 合并并发同键未命中请求，避免缓存击穿。
  - `Config.Now` 可注入时钟便于测试；`MaxEntries` 提供容量上限与确定性淘汰。

## 快速示例

```go
import (
    "context"
    "prescreen.local/ps-8a502055a8/dnsmsg"
    "prescreen.local/ps-8a502055a8/dnscache"
)

// 线协议
msg, err := dnsmsg.Parse(wireBytes)
raw, err := msg.Pack()

// 缓存
cache := dnscache.New(dnscache.Config{})
cache.StoreResponse(qname, dnsmsg.TypeA, dnsmsg.ClassIN, response)
res, err := cache.Get(ctx, qname, dnsmsg.TypeA, dnsmsg.ClassIN, loader)
```

## 测试

`go test -race ./...` 覆盖指针环路/自环/前向/越界攻击、压缩往返与大小写保留、
NXDOMAIN/NODATA 负缓存 TTL 与过期、CNAME 链最小 TTL 合并与环路/跳数上限、
越界 Glue/Authority 丢弃、容量淘汰以及 singleflight 并发合并。
