分发审计网关需要在字节流任意切分到达且无法向后回溯定位中央目录的情况下，实时增量解包带有流式数据描述符标记的顺序压缩归档流（包含未压缩存储条目、可选的带签名或不带签名十二至十六字节流式尾部描述符、以及六十四位扩展长度额外字段），精准拦截伪造嵌套路径穿越、前后长度校验和不一致以及截断流。

为该 Go 网关交付纯标准库零第三方依赖的流式顺序归档解析组件，支持单字节任意分片喂入与条目载荷流式吐出，遇到格式或校验和违规时返回精确字节偏移并支持重置。

在 1 字节至随机分片、跨文件头与数据描述符撕裂、大文件扩展头混合压测下，还原条目序列与标准参照 100% 一致；常驻缓冲内存不超过 64 千字节。

## 交付实现

纯 Go 标准库、零第三方依赖的流式顺序 ZIP 本地条目解析组件位于 `zipstream` 包；`cmd/zipaudit` 是网关侧审计 CLI 集成示例。

### 能力

- 推送式增量喂入：`Parser.Feed([]byte)` 接受任意分片（小到 1 字节），也实现 `io.Writer`；`Parser.Finish()` 标记流结束并判定截断；`Parser.Reset()` 重置后可复用。
- 顺序解析本地文件头（`PK\x03\x04`）+ 名称 + 额外字段 + 载荷 + 数据描述符，不依赖中央目录、不回溯。
- 压缩方法：`0` Store 与 `8` Deflate（`compress/flate` 流式解压，载荷分块回调）。
- 数据描述符：置位 bit 3 后支持带签名 16 字节（`PK\x07\x08` + CRC + 双长度）与不带签名 12 字节；长度未知的 Store 条目通过“签名锚点 + CRC/长度校验”扫描定界；长度未知的 Deflate 以解压流自身边界精确计数。
- ZIP64：解析本地额外字段 `0x0001` 的 64 位长度（`0xFFFFFFFF` 标记），并跳过时间戳 `0x5455`、NTFS/Unix 及任意未知 extra。
- 审计拦截：默认拒绝 `..` 嵌套穿越、绝对路径、Windows 盘符/UNC（同时按 `/` 与 `\` 分段，错误偏移精确到违规组件起点）；交叉校验实测 CRC32/压缩长度/解压长度与描述符、前端字段；截断在 EOF 偏移返回 `ErrTruncated`。
- 所有格式/校验错误返回 `*zipstream.Error`，含绝对字节偏移与 `errors.Is` 可分类的哨兵（`ErrUnsafePath`、`ErrChecksum`、`ErrLengthMismatch`、`ErrTruncated`、`ErrBadSignature`、`ErrBadExtra`、`ErrUnsupportedMethod` 等）。
- 内存：载荷从不整包缓存；解析器自有输入缓冲在消费后压缩并在超过 64KiB 时收缩，deflate 输出暂存 16KiB；白盒测试断言大文件分块喂入时缓冲上限。

### 用法

```go
collector := zipstream.NewCollector() // 或实现自定义 Handler
p := zipstream.NewParser(collector)
for {
    n, err := conn.Read(buf)
    if n > 0 {
        if err := p.Feed(buf[:n]); err != nil {
            var pe *zipstream.Error
            if errors.As(err, &pe) { log.Printf("offset=%d kind=%v", pe.Offset, pe.Kind) }
            return err
        }
    }
    if err == io.EOF { break }
}
if err := p.Finish(); err != nil { /* 截断/校验违规 */ }

for _, rec := range collector.Records() {
    fmt.Println(rec.Entry.Index, rec.Entry.Name, rec.Entry.CRC32, len(rec.Payload))
}
```

`zipstream.Parse(r, handler)` 提供 `io.Reader` 便捷入口；CLI：

```sh
go run ./cmd/zipaudit -chunk=1 archive.zip   # 单字节分片审计，逐条输出 JSON
cat archive.zip | go run ./cmd/zipaudit -chunk=4096
```

### 验证

```sh
go test ./... -count=1          # 标准 archive/zip 对照 + 全分片矩阵 + 攻击/截断/重置
go test -race ./zipstream       # 并发泵竞态检测
go test ./zipstream -fuzz=FuzzParserArbitraryBytes -fuzztime=20s
go test ./zipstream -bench=BenchmarkParser -benchtime=300ms
```

测试用 `archive/zip` 生成真实归档（零前端长度 + 签名描述符 + 中央目录尾、UTF-8 名称、时间戳 extra、Store/Deflate、目录、256KiB 零数据）作为标准参照，在 1/2/3/…/4096 固定分片与多种种子随机分片下逐条比对名称、方法、载荷与 CRC，序列 100% 一致；另有手工构造的 12/16 字节描述符、ZIP64 混合 extra、路径穿越、前后端字段篡改、逐前缀截断与 Reset 复用用例。
