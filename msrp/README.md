# msrp — 安全的 MSRP 流式解析与分块重组核验包

仅依赖 Go 标准库，实现 RFC 4975 / RFC 4976 风格的 MSRP 帧严格解码、
`Byte-Range` 长度锚定防走私、会话路径授权与带冲突检测/配额/黑名单的
分块重组状态机。面向 RCS / 企业统一通信中继网关。

导入路径（模块名见仓库根 `go.mod`）：

```go
import "formal.local/w03-d628e1f146/msrp"
```

## 三个核心 API

- `msrp.SessionRegistry` — 会话登记与授权。`BindPair(connID, localSessions, remoteSessions)`
  登记一条已鉴权连接上的通信双方会话 ID；`VerifyPaths` 强制
  `From-Path` 属于本连接鉴权方、`To-Path` 属于对端。
- `msrp.Decoder` — 流式帧解码器。`NewDecoder(r, opts)` + `Next() (*Frame, error)`，
  严格 CRLF、请求行/ tid / method 校验、`To-Path`/`From-Path` 必须为首两条、
  关键头去重、`msrp://`/`msrps://` URI 校验、`Byte-Range` 边界校验；
  载荷按 `Byte-Range` 长度精确读取，结束行 tid/flag 严格核验，并扫描载荷内
  伪造的结束定界符。任何 `*msrp.Violation` 都是致命帧错误，应关闭连接。
- `msrp.Reassembler` — 按 `(ConnID, ToPath.SessionID, FromPath.SessionID, Message-ID)`
  隔离的重组状态机。`Accept(connID, *Frame) (*Message, error)`：
  乱序/重叠区间逐字节比对（不一致即 `ErrTamperConflict` 并永久黑名单）、
  `total` 数值或 `*` 均受 `MaxMessageBytes` 配额约束、
  `MaxConcurrentMessages` 限制未完成消息数、`#` 中止与冲突作废进入终态黑名单，
  迟到的 `+`/`$` 一律 `ErrMessageBlacklisted`。

`msrp.Relay` 是把三者串起来的网关编排器：`NewRelay(reg, decOpts, reasmCfg)`
然后 `ProcessStream(connID, r, emit)`，完整消息回调 `emit(*Message)`；
解码器违规以错误返回（流终止），重组终态事件经 `OnTerminal` 观察。

## 快速示例

```go
reg := msrp.NewSessionRegistry()
_ = reg.BindPair("conn-42", []string{"alice-sid"}, []string{"bob-sid"})

re := msrp.NewReassembler(msrp.Config{MaxMessageBytes: 64 << 20, MaxConcurrentMessages: 128})
re.SetRegistry(reg)

dec := msrp.NewDecoder(conn, msrp.DefaultOptions())
for {
    frame, err := dec.Next()
    if errors.Is(err, io.EOF) { break }
    if err != nil { var v *msrp.Violation; /* 记录并断开连接 */ _ = v; return err }
    msg, err := re.Accept("conn-42", frame)
    if err != nil { /* 授权/冲突/中止/配额/黑名单策略 */ continue }
    if msg != nil {
        // msg.Data 为重组完成的完整正文，可送入前置内容审查。
    }
}
```

## 防走私与安全不变量

1. 帧边界以 `Byte-Range` 计算的载荷长度为权威：空行后恰好读取
   `end-start+1` 字节（`1-0` 表示 0 字节空正文），随后必须是
   `-------<同一tid><$|+|#>\r\n`。
2. 若定界符位置与 Range 长度不一致（载荷中提前出现伪造结束行），
   或载荷内出现与本帧 tid 相同的结束行形态，解码器返回
   `CodeRangeMismatch` / `CodeForgedDelimiter` 并拒绝整帧。
3. 裸 LF（缺 CR）、`start>end`（非 `1-0`）、`end>total` 等异常立即拒绝。
4. 重叠分块任意单字节差异即作废整条消息并拉黑键；`#` 与冲突键终态化，
   不接受任何迟到分块复活。
5. 路径会话 ID 未绑定到连接的已鉴权双方时，帧不进入重组状态机。

## 测试

```sh
go test ./...
go test -race -cover ./...
go vet ./...
```

覆盖六大验收场景（`scenarios_test.go`）：正常多块乱序重组、正文内伪造结束行
走私拦截、重复关键头拒绝、重叠区间字节冲突检测、已中止消息复活阻断、
跨会话 To-Path 劫持防御；另有 URI/Range/CRLF/配额/并发/竞态与端到端
Relay 测试。全部离线运行，无第三方依赖。
