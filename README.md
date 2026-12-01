# 隧道转发核心：握手抗过载 + 数据面抗重放

面向隧道转发基础设施的可导入 Go 核心包，**零外部依赖**（仅标准库；
BLAKE2s 为包内纯 Go 实现，并通过 Python `hashlib`/OpenSSL 差分向量校验）。

- 模块路径：`prescreen.local/ps-f8aabe44e1`（`go 1.22`）
- 测试：`go test -race ./...` 全部通过

## 包结构

| 包 | 职责 |
| --- | --- |
| `replay` | 数据面 RFC 6479 风格 64 位序列号环形位图滑动窗口（默认 2048 位 = 32×`uint64`）；AEAD 成功后才提交；`2^64-2^13` 计数器阈值强制轮换退役 |
| `cookie` | 控制面高负载感知的无状态 MAC1/MAC2 Cookie 挑战：2 分钟周期 BLAKE2s/HMAC 派生、源 IP 绑定、每源 IP 令牌桶限速 Cookie Reply、队列水位滞回切换 |
| `session` | `Current`/`Previous`/`Next` 三代会话键环，原子平滑轮换，旧代超时原地清零 |
| `tunnel` | 端到端集成测试（真实 AES-GCM 回调串联 Cookie + 键环 + 重放窗口），不含生产代码 |

## 数据面：`replay.Window`

环形位图采用 RFC 6479 的无移位映射：字索引 `(seq >> 6) & (words-1)`，
字内位 `seq & 63`。推进最高已认证序列号时，仅用固定宽度字掩码清除被
头部越过的循环位区间（含环回绕）；跳跃距离 `>= WidthBits` 时整环清零。
每条包的维护工作量与包速率无关，有序推进为常数级位运算，位图从不物理
平移。

状态提交采用两阶段协议，伪造大序号包无法推进窗口：

```go
w := replay.NewDefault() // 2048 位窗口，阈值 replay.RotationThreshold

// 方式一：一条龙（推荐接入 AEAD）
res := w.Verify(seq, func(seq uint64) error {
    _, err := gcm.Open(nil, nonce(seq), packet, nil) // AEAD 认证回调
    return err
})
if !res.Committed() { /* 重放/过旧/认证失败/需轮换，按 res.Outcome 处理 */ }

// 方式二：显式两阶段
if w.Check(seq) == replay.VerdictAccept {
    if err := aeadOpen(seq, packet); err == nil {
        switch w.Commit(seq) {
        case replay.OutcomeCommitted: // 记录
        case replay.OutcomeRotation:   // 越过 2^64-2^13，本代退役，立即换钥
        }
    }
    // 认证失败：不调用 Commit，窗口零污染
}
```

阈值常量 `replay.RotationThreshold = 0xFFFFFFFFFFFFE000`（即 `2^64-2^13`）。
提交到达阈值的包后窗口进入 retired，`Check`/`Commit`/`Verify` 一律拒绝旧
会话；安装新一代密钥后调用 `w.Reset()` 复用窗口。可用
`replay.Config{WidthBits: 4096, RotationThreshold: ...}` 调整宽度/阈值
（宽度必须是 ≥2048、为 64 倍数的 2 的幂）。

## 控制面：`cookie.Manager`

Cookie 为自包含无状态令牌：

```
token = [8B 大端周期索引 p][32B MAC2 标签]
k_p   = HMAC-BLAKE2s(masterKey, "cookie-mac2/v1" || p)      // 周期轮换密钥
tag   = HMAC-BLAKE2s(k_p, canonicalSourceIP || p)           // MAC2
```

默认轮换周期 `cookie.DefaultCookiePeriod = 2 * time.Minute`；可选 `Grace`
在边界后保留上一周期的短暂重叠。MAC1 为握手消息上的
`HMAC-BLAKE2s(mac1Key, message)`，由 `cookie.ComputeMAC1`/`VerifyMAC1`
提供，比较均为常数时间。

```go
clock := &myClock{} // 可注入时钟，便于测试周期边界
auth  := cookie.NewAuthority(cookie.AuthorityConfig{Now: clock.Now})
gate  := cookie.NewLoadGateHysteresis(highWatermark, exitWatermark)
lim   := cookie.NewIPLimiter(cookie.IPLimiterConfig{RatePerSecond: 20, Burst: 40, Now: clock.Now})
mgr   := cookie.NewManager(cookie.ManagerConfig{
    Authority: auth, Gate: gate, Limiter: lim, MAC1Key: mac1Key,
})

gate.UpdateDepth(queueLen) // 队列水位超限 -> UnderLoad()
r := mgr.Process(cookie.Handshake{
    SourceIP: srcIP, Message: hsBytes, MAC1: mac1, Cookie: echoedCookie,
})
switch r.Decision {
case cookie.DecisionAccept:         // 未超载，或 Cookie 有效 -> 进入握手状态机
case cookie.DecisionChallenge:      // 发送 Cookie Reply，载荷为 r.Cookie
case cookie.DecisionRateLimited:    // 该源 IP 令牌桶耗尽，抑制 Reply
case cookie.DecisionBadMAC1:        // MAC1 失败，静默丢弃
}
```

`IPLimiter` 为每个源 IP 维护独立令牌桶（`Allow` 按经过时间补 token，
`Prune(idle)` 清理空闲桶以防伪造源 IP 撑大映射）。`LoadGate` 带进入/退出
双水位滞回，避免边界抖动反复切换模式。

## 会话键：`session.KeyRing`

```go
ring := session.NewKeyRing(30 * time.Minute) // Previous 的重叠排空 TTL
cur := ring.Current()                        // 新会话使用 Current
id  := ring.Rotate(now)                     // Current->Previous(带超时)，Next->Current，铸造新 Next
ring.PurgeExpired(now)                      // 到期旧代原地清零并移除
key, err := ring.KeyForGeneration(oldID)    // 重叠期内旧会话仍可取钥；过期/驱逐返回错误
ring.Zero()                                 // 关停时清零全部密钥
```

轮换在互斥锁内原子完成；三环之外不保留更多代，提前再次轮换会立即清零
被取代的旧 Previous。

## 验证

```bash
go build ./...
go vet ./...
go test ./...
go test -race -count=1 ./...   # 边界 + 并发 race 验收
go test -race -count=3 ./...   # 重复跑排除偶发
```

测试覆盖（均在 `*_test.go` 中）：

- 窗口全宽滑动、`delta == width` 与环回绕掩码边界、环别名旧位清除回归、
  跨整窗大跳整环清零、随机操作流与朴素模型等价；
- AEAD 失败/伪造大序号/伪造阈值包后窗口与位图零污染、并发同序号仅一次提交、
  16 goroutine 混合负载 `-race`；
- 真实常量 `2^64-2^13` 的阈值边界、退役后拒绝旧会话、`Reset` 新一代；
- BLAKE2s/HMAC 对 Python `hashlib` 差分向量（含 0–200 字节分块与键控）；
- Cookie 2 分钟周期严格边界、Grace 重叠、源 IP/篡改/畸形绑定、并发签发校验；
- 令牌桶精确补 token/突发、每 IP 隔离与 Prune、水位滞回；
- Manager 未超载直通、超载挑战→重试接受、错误 Cookie、按 IP 限速、并发；
- 三代键环平滑切换、超时 backing array 清零、提前轮换驱逐、`Zero`、并发 race；
- `tunnel` 端到端：水位→Cookie 挑战重试→周期轮换→AES-GCM 数据面→
  阈值式换钥+窗口复位→旧代超时清零，以及 8 goroutine 网关并发 race。
