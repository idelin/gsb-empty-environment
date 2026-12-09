# pgstream

`pgstream` 是一个仅依赖 Go 标准库的 PostgreSQL 线协议 v3 增量流式解析包，面向旁路代理、协议审计和元数据治理宿主。它可以接收任意 TCP 分片边界，输出确定性的结构化协议消息与 `DataRow` 字段事件，并在首个协议违规字节处中止。

导入路径：

```go
import "formal.local/w10b3-388952ed9e/pgstream"
```

## 快速开始

```go
handler := func(event pgstream.Event) error {
    switch event.Kind {
    case pgstream.EventInitial:
        // event.Initial: Startup / SSL / GSS / Cancel
    case pgstream.EventMessage:
        // event.Message: Query、Parse、Bind、Describe、Execute、
        // RowDescription、ErrorResponse、CopyResponse 等
    case pgstream.EventRow:
        for _, column := range event.Row.Columns {
            switch {
            case column.Null:
                // column.Length == -1，SQL NULL
            case column.Length == 0:
                // 非 NULL 的空字符串/空字节值
            default:
                // column.Value 仅在当前回调期间有效
                _ = column.Value
            }
        }
    }
    return nil
}

parser := pgstream.NewParser(
    handler,
    pgstream.WithDirection(pgstream.DirectionServer),
)

buffer := make([]byte, 64<<10)
for {
    n, err := conn.Read(buffer)
    if n > 0 {
        if feedErr := parser.Feed(buffer[:n]); feedErr != nil {
            var parseErr *pgstream.ParseError
            if errors.As(feedErr, &parseErr) {
                fmt.Printf("code=%s offset=%d: %v\n", parseErr.Code, parseErr.Offset, parseErr)
            }
            return feedErr
        }
    }
    if errors.Is(err, io.EOF) {
        break
    }
    if err != nil {
        return err
    }
}
return parser.Finish()
```

也可以直接使用 `pgstream.ParseReader(r, handler, opts...)`，或对小型完整夹具使用 `pgstream.ParseAll(data, opts...)`。`Parser` 同时实现 `io.Writer`，可由 `io.Copy` 驱动；EOF 后仍需调用 `Finish` 检查截断和未终止的 Copy 状态。

## 方向与首包

- `DirectionClient`：解析 frontend → backend 流，首包按无类型长度报文处理。
- `DirectionServer`：解析 backend → frontend 标准消息流。
- `DirectionAuto`：根据首字节、初始请求码和消息形状自动识别；遇到 Startup/SSL/Cancel 后按客户端流处理。

无类型首包支持：

- `StartupMessage`：协议版本必须为 3.0（`196608`），解析全部 key/value 与终止 NUL。
- `SSLRequest`（`80877103`）和 `GSSENCRequest`（`80877104`）：长度必须为 8。
- `CancelRequest`（`80877102`）：长度必须为 16，并解析 PID 与 secret key。

随后进入 `type byte + uint32 BE length` 标准帧。长度包含 4 字节长度字段自身，最小合法值为 4。

## 协议覆盖

- 扩展查询流水线：`Parse(P)`、`Bind(B)`、`Describe(D/S-P)`、`Execute(E)`、`Sync(S)`、`Flush(H)`、`Terminate(X)`、`FunctionCall(F)`。
- 简单查询与认证/参数/键数据：`Query(Q)`、`Authentication(R)`、`ParameterStatus(S)`、`BackendKeyData(K)`、`Notification(A)`。
- 结果集：`RowDescription(T)`、`DataRow(D)`、`CommandComplete(C)`、`ReadyForQuery(Z)`、`ParseComplete(1)`、`BindComplete(2)`、`CloseComplete(3)`、`ParameterDescription(t)`、`NoData(n)` 等。
- 多字段告警/错误：`ErrorResponse(E)` 与 `NoticeResponse(N)` 的 field type、CString value 和最终零字节。
- Copy 子协议：`CopyInResponse(G)`、`CopyOutResponse(H)`、`CopyBothResponse(W)`、`CopyData(d)`、`CopyDone(c)`、`CopyFail(f)`。
- 对方向别名 `D/E/S/H` 使用方向配置或载荷结构分类，避免把客户端 `Describe/Execute/Sync/Flush` 与服务端 `DataRow/Error/ParameterStatus/CopyOut` 混淆。

## NULL 与空值

`DataRow` 字段长度前缀是有符号 Int32：

| 长度 | 含义 | `Column.Null` | `Column.Length` |
|---:|---|---:|---:|
| `-1` | SQL NULL | `true` | `-1` |
| `0` | 非 NULL 空值（空文本或空字节串） | `false` | `0` |
| `>0` | 字段值字节数 | `false` | 长度 |

因此，值为单个 `0x00` 的字段长度是 `1`，不会与长度 `-1` 的 NULL 或长度 `0` 的空值混淆。

## 错误与偏移

所有协议错误均返回 `*pgstream.ParseError`，并可用 `errors.Is` 匹配对应哨兵错误：

```go
var parseErr *pgstream.ParseError
if errors.As(err, &parseErr) {
    switch parseErr.Code {
    case pgstream.CodeInvalidLength:
    case pgstream.CodeColumnCount:
    case pgstream.CodeMissingTerminator:
    case pgstream.CodeUnknownProtocol:
    case pgstream.CodeCopyTransition:
    case pgstream.CodeTruncated:
    }
}
```

`Offset` 是相对于传入同一个 `Parser` 的字节流起点的零基偏移。长度字段、列计数字段、违规 Copy 类型字节等报告其起始位置；缺失 NUL 或 EOF 截断报告下一个期望字节的位置。解析器遇到首个致命错误后进入中止状态，后续 `Feed`/`Finish` 返回同一错误。

主要错误类别：

- `invalid_message_length`：首包或标准帧长度非法、字段长度小于 `-1` 或超出消息。
- `column_count_out_of_range`：负列数，或列数无法由声明载荷容纳。
- `missing_string_terminator`：CString 在消息边界前没有 NUL。
- `unknown_protocol_version`：Startup 版本不是 PostgreSQL 3.0，或初始请求码无法识别。
- `invalid_copy_transition`：CopyData/CopyDone/CopyFail 出现在空闲态，或完成/失败后继续非法跃迁。
- `truncated_stream`：声明帧、结构字段或活跃 Copy 状态在 EOF 前不完整。

## 内存与性能

- 解析器只保存未完成帧和跨片状态；滑动缓冲会紧凑并复用底层数组。
- `DataRow` 字段值和行字段数组采用回调期零拷贝视图；生产宿主可在回调内直接转发或处理。
- 需要保存事件时使用 `pgstream.Collector`，或对单个事件调用 `pgstream.CloneEvent`；`Collector` 会深拷贝事件中的字节切片。
- 不会按行累积消息；`ParseAll`/`Collector` 仅用于小型夹具和测试。

在本机（Apple M1 Pro、Go 1.24.2、darwin/arm64）的 400 万行 DataRow 基准中，`GOMAXPROCS=1`、64KiB 切分的多次结果约为 `270–293 MiB/s`；512B/4KiB 切分的稳定结果通常约为 `260–280 MiB/s`，均高于 `250 MiB/s`。热路径接近零分配，单次基准可能受调度或机器负载影响：

```bash
go test ./pgstream -run '^$' -bench BenchmarkDataRowThroughput -benchtime=1x -benchmem
```

1 GiB 生成式行流内存验证：

```bash
PGSTREAM_MEMORY_ROWS=70000000 \
  go test ./pgstream -run '^TestLargeStreamMemoryBound$' -count=1 -v
```

该规模约 1001 MiB 线格式；测试进程 `getrusage ru_maxrss` 约 13 MiB，测试结束后实时 `HeapAlloc` 约 0.2 MiB。

## 测试

```bash
go test ./... -count=1
go vet ./...
go test -race ./pgstream -count=1
```

测试覆盖真实协议夹具、Startup/SSL/Cancel、扩展查询绑定参数、FunctionCall、多字段错误、Copy 成功/失败状态机、NULL/空值/内嵌 NUL、逐字节与确定性随机切分等价、所有错误类别的偏移不变量、`io.Reader` 单字节读取、16 个并发 Parser、fuzz 种子和 1 GiB 流式内存边界。
