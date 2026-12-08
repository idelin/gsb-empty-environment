推理缓存恢复服务顺序读取 32 千字节定长物理页构成的二进制记录流时，底层网络或存储读取的块尺寸与物理页边界毫不对齐：每条逻辑记录可能跨越多页被切为首段、中间段与尾段，每段前置 7 字节定界头（掩码校验码、载荷长度与分段类型），而物理页末尾不足 7 字节的空隙则以全零填充。需要交付供 Go 恢复宿主导入的零第三方依赖流式重组状态机，支持在任意字节位置切分 7 字节分片头、物理页零填充尾区及跨页长记录正文。遇到孤立出现的中间段或尾段、长度越出当前物理页边界、校验失败或序列中断时，须准确报告受损记录范围并在下一个 32 千字节物理页起点无缝重新对齐以恢复读取后续有效记录。限制单条逻辑记录最大组装额度与状态机常驻开销在 128 千字节以内（按受控分片上限配置），保证逐字节喂入与 64 千字节块读取恢复出的完整记录和错误计数完全相同。

---

## 交付实现

模块 `formal.local/w09-2f5367618c` 根包即 `package recover`，仅使用 Go 标准库（`encoding/binary`、`hash/crc32`、`io`、`bytes` 等），无第三方依赖。核心是 `Machine` 字节流状态机；`StreamWriter`/`AppendSegment` 是同契约的参考生产者，`DecodeAll`/`DecodeBytes` 是宿主导入的便捷封装。

### 7 字节分片头契约（大端）

- `[0:4]` 掩码校验码：`CRC-32/IEEE(header[4:7] || payload) XOR ChecksumMask`，默认掩码 `0x9E3779B9`，可用 `WithChecksumMask` 与生产端对齐。
- `[4:6]` 载荷长度 `uint16`，默认每段上限 `PageSize-HeaderSize = 32761`，保证“头 + 载荷”不跨物理页。
- `[6]` 分段类型：`SegmentSingle=1`（单段完整记录）、`SegmentFirst=2`（首段）、`SegmentMiddle=3`（中间段）、`SegmentLast=4`（尾段）。

分段在页内连续摆放且页内容纳；页尾剩余少于 7 字节时以全零填充，解析器亦把页内连续 7 个全零字节识别为填充尾并透明对齐到下一页起点。长记录按页容量切分为 `First → Middle* → Last`，各段载荷顺序拼入同一组装缓冲。

### 宿主导入示例

```go
import recover "formal.local/w09-2f5367618c"

m := recover.New(
    recover.WithMaxRecordBytes(128 << 10), // 单记录组装额度，硬上限 128 KiB
)
m.SetRecordHandler(func(r recover.Record) {
    // r.Data 为组装后的完整记录；回调返回后缓冲可被复用，需留存请拷贝。
    _ = r.Data
})
m.SetDamageHandler(func(d recover.Damage) {
    // d.Kind：orphan_middle/orphan_tail/length_out_of_page/checksum_mismatch/
    // sequence_interrupted/record_too_large/bad_header/truncated_record 等。
    // d.Start/d.End 为受损记录或段的绝对字节范围；d.SkipStart/d.SkipEnd
    // 为丢弃并重新对齐的区间，SkipEnd 恒为 32 KiB 页起点。
    _ = d
})

for {
    n, err := read(buf) // 任意块尺寸，例如 64 KiB；与页边界无需对齐
    if n > 0 { _, _ = m.Write(buf[:n]) }
    if err == io.EOF { break }
}
stats := m.Finish() // 末条未闭合记录会以 truncated_record 上报
_ = stats.Records; _ = stats.Damages; _ = stats.ByKind
```

需要一次性收集结果时使用 `recover.DecodeAll(r, opts...)`（内部按 64 KiB 块读取，返回拥有独立副本的 `Result.Records/Damages/Stats`）或 `recover.DecodeBytes(data)`。

### 故障报告与对齐

| 故障 | `DamageKind` | 范围语义 |
| --- | --- | --- |
| 无开放首段即遇中间/尾段 | `orphan_middle` / `orphan_tail` | 孤立段 `[headerStart, headerStart+7+length)` |
| 头声明长度越过当前页边界 | `length_out_of_page` | 段头起点至当前页末，`DeclaredEnd` 给出声明外延 |
| 段掩码校验失败 | `checksum_mismatch` | 所属逻辑记录 `[recStart, 段末)` |
| 分段序列中断（如组装中再遇 First/Single） | `sequence_interrupted` | 未完成旧记录 `[recStart, 新头起点)` |
| 超过 128 KiB 组装额度/分片上限 | `record_too_large` / `fragment_too_large` | 对应记录或段范围，且不超额分配 |
| 未知类型头 / 流末截断 | `bad_header` / `truncated_record` / `truncated_header` | 触发单元的精确字节区间 |

任何故障后状态机进入跳过态，丢弃当前页剩余字节，在 `SkipEnd`（下一个 32 KiB 物理页起点）无缝恢复解析，因此后续页内有效记录不受影响。所有偏移均为喂入流的绝对偏移，与 `Write` 分块方式无关。

### 资源边界与等价性

- `Machine` 同一时刻只组装一条记录，缓冲容量恰为 `MaxRecordBytes`（默认且上限 `128<<10`，可用 `WithMaxRecordBytes` 调小），记录发出或故障中止后立即释放；其余状态为固定 7 字节头累加器与滚动 CRC，不缓存整页或整条流。
- 字节核逐字节推进且不依赖块边界；测试 `TestStreamRoundTripAndChunkEquivalence`、`TestMixedFaultStreamByteVersus64K`、`TestRandomizedChunkAndMutationEquivalence` 等断言逐字节喂入与 64 KiB（及 1/2/7/4096/32768/32769/65537/随机块等）喂入得到完全相同的记录序列、`Damage` 范围与 `Stats`。

### 验证

```sh
go build ./...
go vet ./...
go test ./... -count=1
go test ./... -race -count=1
```

测试覆盖：多页首/中/尾重组、128 KiB 精确额度与超额度拒绝、零填充尾各缺口、四类规定故障的精确范围与下一页恢复、流末截断、未知头、真实临时文件 64 KiB 读取、随机记录/随机变异/随机分块的差分一致性，以及可运行的 `Example`。
