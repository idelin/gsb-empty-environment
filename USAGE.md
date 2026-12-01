# wgverify — 零依赖 WireGuard UDP 帧核验包

面向边缘零信任隧道网关的公网 WireGuard UDP 卸载场景。仅依赖 Go 标准库
（内置纯 Go BLAKE2s-256/128），可直接被数据面服务导入，完成：

- 四类 WireGuard 帧的严格二进制解析与长度/保留位校验；
- `MAC1`（`mac1_key = BLAKE2s-256("mac1----" || peer_static_pub)`，
  内层为键控 BLAKE2s-128）与高负载 `MAC2`（源 IP Cookie + 2 分钟轮换盐）；
- TAI64N（12 字节大端：8 秒 + 4 纳秒）按对等体严格单调防重放；
- Type 4 的 RFC 6479 风格 2048 位位图滑动窗口，64 位计数器去重/下界检查；
- `counter >= 2^64 - 2^13 - 1` 或会话年龄 `>= 180s` 的硬性阻断。

模块路径：`formal.local/w02-a0d9cfa0d3`，包名 `wgverify`（根包）。

```go
import wgverify "formal.local/w02-a0d9cfa0d3"
```

## 线格式（与 WireGuard 官方尺寸一致）

所有帧首 4 字节为 `Type(1 字节, 值 1..4) + reserved_zero(3 字节, 必须全零)`；
类型/索引/计数器为小端，TAI64N 为大端。

| 类型 | 帧 | 严格长度 | 关键偏移 |
| --- | --- | --- | --- |
| 1 | Handshake Initiation | 148 | `SenderIndex@4`、`Ephemeral@8(32)`、`EncStatic@40(48)`、`Timestamp@88(28，头 12 为 TAI64N)`、`MAC1@116(16)`、`MAC2@132(16)` |
| 2 | Handshake Response | 92 | `SenderIndex@4`、`ReceiverIndex@8`、`Ephemeral@12(32)`、`EncNothing@44(16)`、`MAC1@60`、`MAC2@76` |
| 3 | Cookie Reply | 64 | `ReceiverIndex@4`、`Nonce@8(24)`、`CookieToken@32(32)` |
| 4 | Transport Data | `>=32` | `ReceiverIndex@4`、`Counter@8(u64LE)`、`Ciphertext@16`，密文长度为 16 的倍数 |

## 典型用法

### 1. 严格解析

```go
pkt, err := wgverify.ParseFrame(udpPayload)
if err != nil {
    // errors.Is(err, wgverify.ErrReservedNotZero / ErrFrameLength /
    //          ErrUnknownFrameType / ErrCiphertextAlignment / ...)
    return // 丢弃
}
switch pkt.Type {
case wgverify.FrameTypeInitiation:
    ts, _ := pkt.Initiation.TAI64N()
    mac1 := pkt.Initiation.MAC1()
    _ = mac1
case wgverify.FrameTypeTransport:
    counter := pkt.Transport.Counter()
    ciphertext := pkt.Transport.Ciphertext()
    _ = counter; _ = ciphertext
}
```

### 2. MAC1 静默防扫描

```go
// staticPub 为 MAC1 派生所用的 32 字节静态公钥；入向握手通常是网关自身公钥，
// 公网扫描者不知道该值，因此无法伪造合法 MAC1。
if !wgverify.VerifyMAC1(frame, gatewayStaticPub) {
    return // 立即静默丢弃：不回包、不进入 DH/状态机
}
```

### 3. 高负载 Cookie / MAC2 抗 DoS

```go
auth := wgverify.NewCookieAuthority() // 盐每 2 分钟轮换，旧盐保留一代宽限
gw := wgverify.NewGatewayWithAuthority(auth)
gw.SetUnderLoad(true) // 由网关负载信号驱动

src := wgverify.SourceEndpoint{IP: srcIP, Port: srcPort}
res := gw.CheckHandshake(frame, peerID, gatewayStaticPub, src, now)
switch res.Action {
case wgverify.ActionAccept:
    // 放行到 Noise/DH 后续流程
case wgverify.ActionDrop:
    // MAC1/解析失败：静默丢弃
case wgverify.ActionCookieChallenge:
    conn.WriteToUDP(res.CookieReply, udpAddr) // 发送 64 字节 Type 3
case wgverify.ActionReject:
    // TAI64N 重放等状态机拒绝
}
```

客户端用挑战帧中的 Cookie 计算 `MAC2 = BLAKE2s-128(key=BLAKE2s-256("mac2----"||cookie),
frame[:len-16])` 后重发 Type 1/2，网关即在同一流程中放行。

### 4. TAI64N 握手防重放

```go
tracker := wgverify.NewTimestampTracker()
err := tracker.Check(peerID, ts) // ts_new > ts_last 才接受；相等/回退返回 ErrTimestampReplay
```

### 5. Type 4 滑动窗口与会话硬限

```go
session := wgverify.NewTransportSession(sessionStart)
transport, err := wgverify.CheckTransportFrame(frame, session, now)
// ErrCounterReplay ：重复计数器或落后窗口下界（2048）
// ErrCounterLimit  ：counter >= 0xFFFFFFFFFFFFDFFF (2^64-2^13-1)
// ErrSessionExpired：now-start >= 180s
```

也可直接使用 `wgverify.CounterWindow`（`Check(counter)`）与
`wgverify.TransportSession`（`Check(counter, now)`）组合自定义状态归属。

## 自测

```bash
go test ./...
go test -race ./...
go vet ./...
```

测试覆盖：四类帧解析与全部保留位/长度/类型/对齐拒绝；BLAKE2s-256 与
OpenSSL/Node 标准向量一致（含跨块长度）；MAC1/MAC2 独立验算、篡改与错钥拒绝；
高负载缺失/错误 MAC2 拦截与 Cookie 挑战恢复；TAI64N 相等/回退阻断与对等隔离；
2048 位窗口乱序放行、重复拦截、边界与大跳变，以及随机模型对拍；计数器上限与
180s 会话超时。
