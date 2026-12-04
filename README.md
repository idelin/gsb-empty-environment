边界路由器与微服务 API 网关在执行精细化服务质量（QoS）承诺速率与峰值突发计量时，既需要零定时器开销的通用信元速率算法（GCRA, 虚拟调度时间 TAT），也需要符合 IETF RFC 2697（单速三色标记 srTCM）与 RFC 2698（双速三色标记 trTCM）的色盲/色敏（Color-Blind / Color-Aware）流量着色器。请基于 Go 标准库实现可嵌入网关数据平面的流量计量与三色标记包。核心机制须包括：1）纯整数纳秒级 GCRA 计量器：维护理论到达时间 `TAT`、发射间隔 `T` 与突发容差 `tau`，支持变长报文/多令牌权重 `cost` 的原子预检（`Peek` 不修改状态）与提交（`Allow`），精确返回合规状态、剩余突发配额与下次允许纳秒时间，严禁浮点累积漂移；2）完整实现 RFC 2697 srTCM（`CIR`、`CBS`、`EBS`：双桶 `Tc` 与 `Te` 按 `CIR` 级联溢出补充）与 RFC 2698 trTCM（`CIR`、`CBS`、`PIR`、`PBS`：双桶独立按 `CIR`/`PIR` 补充，先判定 `Tp < B` 标 `Red`，再判定 `Tc < B` 标 `Yellow`，否则标 `Green` 并扣减双桶）；3）严格区分 Color-Blind 模式（忽略入包原色）与 Color-Aware 模式（入包已为 `Red` 永不升级，入包为 `Yellow` 最高只能保持 `Yellow` 且仅检查对应桶），支持单包尺寸超过 `CBS`/`PBS` 的边界判定以及高精度离线时钟注入测试。测试须以理论离散微积分参考模型验证双算法色盲/色敏全矩阵、大包溢出边界与长时间空闲后桶容量精确钳位。

## 实现

包路径 `qos`，仅依赖 Go 标准库，所有算法均为纯整数运算（纳秒时间 + 整数令牌），无浮点累积、无后台定时器；时间由调用方显式注入（另提供墙钟便捷入口），便于离线确定性测试。

- `qos/gcra.go`：TAT 形式 GCRA。`NewGCRA(T, tau)` / `NewGCRAFromRate(rate, burst)` 构造；`Peek(now, cost)` 只读预检不改状态，`Allow(now, cost)` 提交并推进 TAT，返回 `Decision{Allowed, Remaining, NextAllowed, RetryAfter}`；拒绝时状态不变。
- `qos/srtcm.go`：RFC 2697 srTCM（CIR/CBS/EBS），`Tc` 补满后的溢出级联补充 `Te`。
- `qos/trtcm.go`：RFC 2698 trTCM（CIR/CBS/PIR/PBS），`Tc`/`Tp` 按各自速率独立补充；严格按 `Tp < B → Red`、`Tc < B → Yellow`（仅扣 Tp）、否则 Green（双桶同扣）判定。
- `qos/color.go`：`Color`（Green/Yellow/Red）、`Mode`（ColorBlind/ColorAware）与统一 `Marker` 接口。

亚令牌精度通过每桶独立的整数余数累加器（`rate*dt + carry` 再除以 1e9）保证，短周期重复补充不丢令牌；乘法/加法带 int64 饱和保护。类型内部使用互斥锁，可安全并发嵌入数据平面。Color-Aware 模式下入包 Red 永不升级，Yellow 仅检查对应桶且最高保持 Yellow；单包超过桶深时按 RFC 边界规则处理，时间回退不会令令牌倒流。

### 快速示例

```go
g, _ := qos.NewGCRAFromRate(10_000, 8) // 10000 单元/秒，空闲可突发 burst+1 个单元包
if d := g.Allow(nowNs, packetSize); !d.Allowed {
    // d.RetryAfter 为需等待纳秒数，d.Remaining 为剩余突发配额
}

sr, _ := qos.NewSrTCM(qos.ColorAware, 1_000_000, 8_000, 4_000)
if sr.Mark(nowNs, packetSize, preColor) == qos.Red {
    // 丢弃或降级
}

tr, _ := qos.NewTrTCM(qos.ColorBlind, 1_000_000, 2_000_000, 8_000, 8_000)
_ = tr.Mark(nowNs, packetSize, qos.Green)
```

### 测试

`go test ./...`（建议加 `-race`）。测试内含独立结构的离散整数参考模型（`refGCRA`/`refSr`/`refTr`），覆盖双算法 × 色盲/色敏 × 入包三色的 5000 事件随机全矩阵、单包超 CBS/PBS/EBS 边界、Color-Aware 不升级规则、亚令牌边界时序与无漂移、长时间空闲后桶容量精确钳位、时间回退保护及并发安全。
