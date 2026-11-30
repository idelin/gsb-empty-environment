# QPACK 安全状态机（RFC 9204）

这是一个可导入的 Go 包，提供原始字节级 QPACK 编码器与解码器。实现仅使用
Go 标准库，不联网，也不依赖任何外部 QPACK/Huffman 库。

## 已实现

- RFC 9204 99 项静态表。
- FIFO 动态表，条目大小严格为 `len(name)+len(value)+32`。
- 绝对索引、相对索引、基后索引及 RIC 回绕窗口换算。
- 前缀整数、QPACK 字符串（原始与 Huffman）编解码。
- 编码器流四条指令：Set Dynamic Table Capacity、Insert With Name
  Reference、Insert With Literal Name、Duplicate。
- 解码器流三条指令：Section Acknowledgment、Stream Cancellation、Insert
  Count Increment。
- 完整字段行编码，包括静态/动态索引、基后索引、名字引用、字面名字和
  never-index 位。

## 安全不变量

- 解码头块前精确还原 `Required Insert Count` 与 `Delta Base`。RIC 超前时
  挂起该流；不同阻塞流数量超过配置上限时返回
  `QPACK_DECOMPRESSION_FAILED` 对应的 `ErrDecompressionFailed`。
- 成功解码时校验 RIC 恰好等于所引用动态表最大绝对索引加一，拒绝人为放大
  RIC 造成的无效阻塞。
- 编码器为每条动态表项维护未确认流引用计数。插入或降低容量需要驱逐被钉住
  条目时返回 `ErrEvictionBlocked`，且不修改表。
- 拒绝伪造 Section Acknowledgment、未知 Stream Cancellation、零值或超过
  本地 Insert Count 的 Insert Count Increment，以及超过通告上限的
  Set Dynamic Table Capacity。
- 字段段、字段数量、阻塞流数量及控制流残留缓冲区都有可配置上限。
- 流指令支持分片输入；错误状态会锁定为 `ErrFatal`。

## 快速使用

```go
enc, _ := qpack.NewEncoder(4096, 100)
dec, _ := qpack.NewDecoder(4096, 100)

capacity, _ := enc.SetDynamicTableCapacity(4096)
insert, _ := enc.Insert("x-trace", "abc123")
_, _ = dec.ProcessEncoderStream(append(capacity, insert...))

block, _ := enc.EncodeFieldSection(0, []qpack.HeaderField{
	{Name: "x-trace", Value: "abc123"},
	{Name: ":method", Value: "GET"},
})
fields, _ := dec.DecodeFieldSection(0, block)

// 将解码器反馈送回编码器，释放动态表引用。
_ = enc.HandleDecoderStream(dec.TakeDecoderStreamInstructions())
_, _ = fields, block
```

解码器在 RIC 超前时返回 `*qpack.BlockedError`（同时满足
`errors.Is(err, qpack.ErrBlocked)`）。后续编码器流指令使插入数满足要求时，
`ProcessEncoderStream` 会返回已解除阻塞的字段段，或可调用
`DecodeBlocked` 单独重试。

`go test ./...` 覆盖乱序阻塞超限、引用感知驱逐、非规范 RIC、伪造反馈、
索引越界、基后索引、敏感字段以及正常多流回环。
