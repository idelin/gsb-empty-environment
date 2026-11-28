Prometheus TSDB 在高并发指标采集与远端回补场景中，除了标准的有序 Head 块 Gorilla（Delta-of-Delta 时间戳 + IEEE-754 浮点 XOR 前导/尾随零）位级压缩外，还必须处理**乱序样本（Out-Of-Order, OOO）**与**范围墓碑删除（Tombstones）**：当到达的样本时间戳早于当前序列最新时间戳（但在允许的 `out_of_order_time_window` 内）时，不能直接写入有序 XOR 块（会破坏 Delta-of-Delta 单调假设），而必须写入独立的 OOO Head 缓冲（按时间戳排序、同时间戳保留最后写入值或去重，超窗口则拒绝返回 `ErrOutOfOrder`！）；查询任意区间 `[mint, maxt]` 时，必须实时将有序 Chunk 迭代器与 OOO 乱序 Chunk 迭代器做多路归并（同时间戳按规范优先级去重，并跳过所有落在 `Tombstone` 闭区间 `[t_min, t_max]` 内的已删样本，甚至跳过含 `StaleNaN` 的特殊 IEEE-754 静默 NaN 标记！）；落盘压缩时将重迭时间范围的有序块与 OOO 块精确切分对齐到固定块边界（如 2 小时窗口）并剔除墓碑覆盖区间。为可观测性时序数据库交付可导入的零外部依赖 Go TSDB 编解码、OOO 合并与墓碑查询包。规则：1）严格实现 Prometheus 规范的位级 `XORChunk` 编解码器（首样本 varint 时间戳 + 64 位浮点，次样本 uvarint delta + XOR，后续 4 档变长 Delta-of-Delta：`0` / `10`+14位 / `110`+17位 / `1110`+20位 / `1111`+64位，以及 IEEE-754 `float64` XOR 复用/新窗口前导零 5 位 + 有效位长 6 位编码，精确保留 `StaleNaN = 0x7ff0000000000002` 位模式！）；2）实现 `OOOHead` 乱序写入缓冲与 `out_of_order_time_window` 动态边界判定（基于当前最大时间戳推进窗口下界，超界拒绝）；3）实现有序块 + OOO 块 + 多区间 `Tombstones`（合并重叠墓碑闭区间）的流式归并查询迭代器；4）实现块落盘压缩（Compaction）：合并重叠有序/OOO 块、按固定对齐窗口切分、永久应用墓碑物理删除并更新倒排索引。验收覆盖 Gorilla XOR 位级编解码与 `StaleNaN` 精确位模式往返、乱序样本超窗拦截与窗内归并去重、多段重叠墓碑精准裁剪以及压缩后块边界对齐与查询结果 100% 一致。

## 包结构（package tsdb，零外部依赖）

- `xor.go` — Prometheus 规范 Gorilla `XORChunk` 位级编解码（DoD 时间戳 4 档变长 + IEEE-754 XOR 前导/尾随零窗口），`StaleNaN` 位模式精确保留。
- `bstream.go` — 位流读写器（writeBit/writeByte/writeBits/varint/uvarint）。
- `ooo.go` — `OOOHead` 乱序缓冲：`Insert` 按 `maxTime - window` 动态下界拦截（`ErrOutOfOrder`），同时间戳 last-write-wins，`Flush` 产出 OOO 块。
- `tombstones.go` — 闭区间 `Tombstones`，`Normalize` 合并重叠区间，`Covers` 二分判定。
- `merge.go` — k 路归并迭代器（参数顺序即同时间戳优先级）、墓碑过滤、`StaleNaN` 跳过、`[mint, maxt]` 闭区间裁剪与 `Query` 组合管线。
- `block.go` / `labels.go` — 块（半开区间 `[MinT, MaxT)`）、序列、FNV-1a 标签哈希与倒排索引（postings 交集查询）。
- `compact.go` — `Compact(window, tombstones, blocks...)`：按序合并重叠有序/OOO 块（先传 OOO 块则回补值优先）、物理删除墓碑覆盖样本、按固定窗口（如 2h）对齐切分并重建倒排索引。

## 快速示例

```go
ooo := tsdb.NewOOOHead(2 * 60 * 60 * 1000) // out_of_order_time_window = 2h
if err := ooo.Insert(lset, t, v); errors.Is(err, tsdb.ErrOutOfOrder) { /* 超窗拒绝 */ }
oooBlock := ooo.Flush()

blocks, err := tsdb.Compact(2*60*60*1000, tombstones, oooBlock, inOrderBlock)
it := tsdb.Query(blocks, ref, mint, maxt, tombstones) // 归并 + 去重 + 墓碑/StaleNaN 过滤
for it.Next() { t, v := it.At(); _, _ = t, v }
```

运行测试：`go test ./...`
