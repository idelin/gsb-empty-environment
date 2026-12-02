浏览器安全沙箱与 Web 内容防病毒代理在放行用户上传或第三方 CDN 下发的 WOFF2 字体文件（W3C WOFF File Format 2.0）前，面临针对字体解析引擎的高危整数溢出与内存越界攻击：攻击者常在表目录的 `UIntBase128` 变长整数中注入前导 `0x80` 非规范编码或超过 5 字节的溢出序列、在 `TableDirectoryEntry` 中伪造 `origLength` 与 `transformLength` 使重构后的 SFNT 表总大小远超 `totalSfntSize` 制造内存分配不足、在 `glyf`/`loca` 变换流中构造越界轮廓计数与 `255UInt16` 异常编码，或通过元数据块与私有数据块区间重叠绕过内容审查。请为该 Go 内容安全网关编写一个可导入的零外部依赖 Go 包，对原始 WOFF2 二进制数据及解码后的 `glyf`/`loca` 变换流执行静态边界与对抗检测。

必须实现的核心解析与安全不变量：
1. **WOFF2 48 字节主头（大端序）严格校验**：校验魔数 `0x774F4632`（`wOF2`）、`flavor` 为合法 OpenType/TrueType/Collection 标识（`0x00010000`、`0x4F54544F`、`0x74746366`）、`length` 严格等于输入文件实际字节数、`numTables > 0`、`reserved == 0`、`totalSfntSize` 按 4 字节对齐且不低于最小 SFNT 头+表目录大小；校验压缩字体数据区、可选扩展元数据块（`metaOffset`/`metaLength`/`metaOrigLength`）与可选私有数据块（`privOffset`/`privLength`）按规范顺序排列（Header + TableDirectory -> CompressedData -> Meta -> Priv），各自 4 字节对齐、互不重叠、无空洞伪造且不越出文件总长。
2. **`UIntBase128` 与 `255UInt16` 规范变长编码强校验**：严格按 WOFF2 §2.5 实现 `UIntBase128` 解码：最多 5 字节、首字节严禁为 `0x80`（拒绝前导零非规范编码）、最终值不得溢出 `uint32`（`> 0xFFFFFFFF`）；实现 `255UInt16` 解码（处理 `253`/`254`/`255` 特殊码值与截断检测），凡出现非规范编码或流截断立即拒收。
3. **WOFF2 Table Directory 与变换一致性核验**：逐项解析 `numTables` 个表目录项（`flags` 低 6 位为已知表索引 `0..62` 或 `63` 跟随 4 字节自定义 Tag，第 6–7 位为变换版本号），验证表 Tag 无重复、自定义 Tag 仅包含可打印 ASCII；对于 `glyf`（表 10）与 `loca`（表 11），必须成对出现且变换版本一致（变换版本 0 表示已应用 WOFF2 变换且携带 `transformLength`，版本 3 表示空变换且不携带 `transformLength`；`loca` 在变换版本 0 时 `transformLength` 必须为 0），其他表变换版本 0 不携带 `transformLength`；校验所有表按 4 字节对齐后的 `origLength` 加上 SFNT 头与表记录总字节数严格匹配头部声明的 `totalSfntSize`（拒绝声明过小诱发堆溢出）。
4. **`glyf`/`loca` 变换子流边界核查接口**：提供针对已解压 `glyf` 变换流（36 字节固定头：`version`、`numGlyphs`、`indexFormat`、`nContourStreamSize`、`nPointsStreamSize`、`flagStreamSize`、`glyphStreamSize`、`compositeStreamSize`、`bboxStreamSize`、`instructionStreamSize`）的结构核验函数：校验 `indexFormat` 仅限 `0`（short）或 `1`（long）、各子流长度之和加上 36 字节严格等于 `glyf` `transformLength`、`bboxBitmap` 长度与 `numGlyphs` 匹配、`loca` 表 `origLength` 严格等于 `(numGlyphs + 1) * (indexFormat == 0 ? 2 : 4)`，并扫描 `nContourStream`（`int16`）与 `compositeStream` 标志位检测负数越界（除 `-1` 复合字形外不得 `< -1`）与复合字形组件索引越界（`glyphIndex >= numGlyphs`）。

导出 `InspectWoff2`、`InspectGlyfTransform`、`Woff2Report` 与结构化缺陷码，配套零外部依赖 `go test` 单元测试，覆盖合法 WOFF2 文件与 `glyf` 变换流、`UIntBase128` 首字节 `0x80` 非规范编码、`UIntBase128` 32 位溢出、`totalSfntSize` 伪造偏小、`glyf`/`loca` 变换版本失配、元数据与私有区重叠、`loca` 长度与 `numGlyphs`/`indexFormat` 冲突以及复合字形索引越界等对抗场景。

## 使用

```go
report := woff2guard.InspectWoff2(rawWOFF2)
if !report.Valid {
	for _, defect := range report.Defects {
		log.Printf("%s: %s", defect.Code, defect.Message)
	}
	return
}

glyf := woff2guard.InspectGlyfTransform(decompressedGlyf, locaOrigLength)
if !glyf.Valid {
	return glyf.Err()
}
```

`InspectWoff2` 只做 WOFF2 容器与目录的静态检查，不执行 Brotli 解压；`glyf` 子流检查应在解压并按 `transformLength` 精确切片后调用。`Woff2Report` 与 `GlyfTransformReport` 的 `Defects` 提供稳定缺陷码，`Err()` 可直接转换为聚合错误。
