# BMP v3 编解码与多视图状态机（RFC 7854 / RFC 8671）

零外部依赖的 Go 包，仅使用标准库，实现 BMP version 3 的原始大端二进制编解码、
严格会话状态机、四视图隔离路由表、Pre/Post-Policy 差异比对与 Stats 计数器追踪。

## 能力概览

- 完整消息：Common Header、Per-Peer Header（`V/L/A/F/O` 标志）、Initiation、
  Termination、Peer Up、Peer Down、Route Monitoring、Stats Reports（14 类）。
- 内嵌 BGP 报文自解析：OPEN、UPDATE、经典 NLRI、MP_REACH/MP_UNREACH_NLRI、
  End-of-RIB（RFC 4724/4760）。
- 严格拒绝：版本号非 `3`、长度越界/截断、TLV 截断、非法 Peer Type、非法标志组合、
  非法 Peer Down 原因、非 UPDATE 的 Route Monitoring。
- 状态机：必须先 Initiation、再 Peer Up；未 Up 拒绝路由；Peer Down 按原因码
  1–5 原子清空该 Peer 全部视图与 EoR，杜绝幽灵路由。
- 视图隔离：路由表按 `(PeerDistinguisher, PeerAddress, PeerAS, ViewType)`
  存储，Post-Policy 撤销不会影响 Pre-Policy 视图。
- 差异接口：`Monitor.DiffPrePost` 输出被入向策略 Rejected 的前缀，以及
  LOCAL_PREF / MED / COMMUNITY 被修改的明细。
- Stats：Gauge 记录瞬时值；Counter 记录当前值、增量并检测回绕/重置。

## 快速开始

```go
import "prescreen.local/ps-ff1db53a5a/bmp"

monitor := bmp.NewMonitor()

// 1. 流式读取 TCP 会话。
reader := bmp.NewReader(conn)
for {
    msg, err := reader.ReadMessage()
    if err != nil {
        return err // 畸形报文在此处即被拒绝
    }
    if err := monitor.HandleMessage(msg); err != nil {
        // 状态机违规（如未 Peer Up 即上路由）在此处返回错误。
        log.Printf("bmp state error: %v", err)
        continue
    }
}

// 2. 查询某 Peer 的 Pre/Post-Policy 差异。
diffs, err := monitor.DiffPrePost(peerKey)

// 3. 查询视图路由、EoR 与计数器。
routes := monitor.Routes(peerKey, bmp.ViewPostPolicyIn)
eor    := monitor.IsEoR(peerKey, bmp.ViewPrePolicyIn,
                        bmp.EoRKey{AFI: bmp.AFIIPv4, SAFI: bmp.SAFIUnicast})
sample, ok := monitor.Stat(peerKey, bmp.StatRejectedPrefixes, 0, 0)
```

## 视图与标志映射

| Peer Type            | 标志组合            | 视图                 |
| -------------------- | ------------------- | -------------------- |
| 0/1/2（真实 Peer）   | `L=0,O=0`           | Pre-Policy In        |
| 0/1/2（真实 Peer）   | `L=1,O=0`           | Post-Policy In       |
| 0/1/2（真实 Peer）   | `O=1`（L/F 必须 0） | Adj-RIB-Out（8671）  |
| 3（Loc-RIB）         | `O=0`，`F` 可选     | Loc-RIB              |

非法组合（如 `O=1` 同时 `L=1`、非 Loc-RIB 携带 `F`、保留位非零）在编解码阶段直接拒绝。

## 测试

```sh
go test ./... -race -cover
```

测试覆盖 IPv4/IPv6 标志位往返、未 Peer Up 拒绝路由、Peer Down 全视图原子清零、
Pre/Post 差异精准识别、Stats Gauge/Counter 追踪及各类畸形报文拒绝。
