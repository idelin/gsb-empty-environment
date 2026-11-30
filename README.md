# arrowipc

`arrowipc` 是一个零外部依赖的 Go 包，直接读写 Apache Arrow IPC Stream：

- 原生实现 Arrow 所需的 FlatBuffers 小端编解码，不依赖 `flatbuffers` 包。
- 支持 `Schema`、`DictionaryBatch`、`RecordBatch` 消息帧及 `0xFFFFFFFF 0x00000000` EOS。
- 支持 `Int32`、`Int64`、`Float64`、`Utf8`、`Binary`、`List`、`Struct` 和字典编码列。
- 每个数据缓冲的起始偏移按 64 字节对齐，`Buffer` 元数据记录未填充的精确长度。
- 任意 `[offset, offset+length)` 切片可重新编码：Validity Bitmap 按位重打包，`Utf8`/`List` 的 32 位偏移数组扣除首元素基址。
- 字典全量替换使用原子指针切换；增量批次复制旧表并追加，旧索引持续有效。
- 解码时校验所有字典索引；物化按需执行，并与索引校验使用同一不可变字典快照。

导入路径为模块根包：

```go
import "prescreen.local/ps-0ab934896e"
```

## 快速使用

```go
schema := arrowipc.Schema{Fields: []arrowipc.Field{
    {
        Name:       "color",
        Nullable:   true,
        Type:       arrowipc.TypeUtf8,
        Dictionary: &arrowipc.DictionaryEncoding{ID: 1, IndexType: arrowipc.TypeInt32},
    },
    {Name: "count", Type: arrowipc.TypeInt64},
}}

var stream bytes.Buffer
writer, err := arrowipc.NewStreamWriter(&stream, schema) // 同时写入 Schema
if err != nil {
    panic(err)
}

// 字典值使用普通 Utf8 数组，不是索引数组。
err = writer.WriteDictionary(1, false, arrowipc.NewUtf8Strings(
    []string{"red", "blue"}, nil, 0,
))
if err != nil {
    panic(err)
}

batch := arrowipc.RecordBatch{
    Length: 3,
    Columns: []*arrowipc.Array{
        arrowipc.NewDictionaryArray(1, arrowipc.TypeUtf8, arrowipc.TypeInt32,
            []int32{0, 1, 0}, nil, 0),
        arrowipc.NewInt64Array([]int64{10, 20, 30}, nil, 0),
    },
}
if err := writer.WriteBatch(batch); err != nil {
    panic(err)
}
if err := writer.Close(); err != nil { // 写入 EOS
    panic(err)
}

reader := arrowipc.NewStreamReader(&stream)
decoded, err := reader.Next() // 自动消费并应用字典批次
if err != nil {
    panic(err)
}

// 默认保留字典索引；按需物化。
materialized, err := decoded.Materialize(reader.Dictionaries())
```

## 切片与重编码

`RecordBatch.Slice` 和 `Array.Slice` 返回共享底层缓冲的零拷贝视图。对切片后的 batch 调用
`MarshalRecordBatch` 时，编码器会：

1. 从 `ValidityOffset` 指定的位位置重新打包 Validity Bitmap，并重新计算 `null_count`；
2. 对 `Utf8`/`Binary` 扣除非零首偏移；
3. 对 `List` 扣除非零首偏移，并只序列化所引用的子列区间；
4. 对 `Struct` 将相同行区间递归应用到每个子列。

因此切片起点不要求是 8 的倍数，嵌套 `List<Struct<...>>` 中的子列位偏移也会被精确保留。

## 帧与错误处理

- `ReadFrame` 返回 `ErrEndOfStream` 表示读到 EOS；流在 EOS 前干净结束则返回 `io.EOF`。
- 截断消息返回 `ErrTruncated`；非法 FlatBuffers、枚举、vtable、缓冲边界返回 `ErrInvalidFrame`。
- 字典缺失、类型不一致、`isDelta=true` 但基线不存在，或索引越界返回 `ErrDictionary`。
- 当前实现仅接受 little-endian schema，不支持压缩 body 或 variadic buffer。

## 验证

```sh
go test ./...
go test -race ./...
go vet ./...
```
