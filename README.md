双栈网络客户端库与出向代理在面对 IPv6 存在隐式黑洞路由或 DNS AAAA/A 记录到达严重偏斜的环境下，直接按序串行 `Dial` 会引发数十秒首包卡顿，而粗暴并发又会放大 SYN 洪泛，因此必须按照 RFC 8305（Happy Eyeballs v2）协调异步解析与交错建连竞赛。请为出向网络客户端实现可导入的 Go Happy Eyeballs v2 建连调度引擎包（仅用标准库与可注入拨号/解析抽象）。包需实现：1）DNS 解析阶段优先发起 AAAA/A 并发查询并在仅收到 A 记录时等待最多 `Resolution Delay`（50ms）才启动 IPv4，防止抢跑；2）按 RFC 6724 与地址族交替规则（IPv6 优先、连续同族上限可配）重排候选地址列表；3）以固定 `Connection Attempt Delay`（默认 250ms，可配上下界）交错触发后续尝试，首个连接成功立即取消所有其余在途尝试并释放句柄，而遇明确 `ECONNREFUSED` 立即推进下一候选无须空等 250ms。通过 IPv6 黑洞超时切换、AAAA 晚到抢跑抑制与全连接并发取消回收测试验证低延迟建连。

## 实现与用法

根包 `happyeyeballs`（导入路径 `prescreen.local/ps-62a2678b6a`）即 RFC 8305 Happy Eyeballs v2 调度引擎，仅使用 Go 标准库；DNS 与拨号分别通过 `DNSResolver`、`Dialer` 接口注入，生产适配器为 `NetResolver`（包装 `net.Resolver` 的 A/AAAA 拆分查询）与 `NetDialer`（包装 `net.Dialer`）。

- `resolve.go`：AAAA/A 并发查询；首个可用族结果到达即启动 `ResolutionDelay` 门控（默认 `50ms`），两族查询均完成则立即合并；仅 A 先到且 AAAA 晚到时在窗口内等待，超时则用已有结果继续。
- `sort.go`：`SortAddresses` 先按 RFC 6724 默认策略表最长前缀匹配排序（`RFC6724Rank`），再做地址族交替；默认 `MaxConsecutiveSameFamily=1` 严格交替且 IPv6 优先，`n>=1` 限制连续同族块长度，`n<0` 关闭交替保留纯 RFC 6724 顺序。
- `dial.go`：首个候选立即拨号，之后按固定 `AttemptDelay`（默认 `250ms`，经 `WithAttemptDelayBounds` 夹取到可配上下界）交错启动；首个成功立即取消竞赛上下文，失败尝试协程通过 `returned` 信号关闭其最终产生的句柄；默认分类器 `IsConnectionRefused` 对 `errors.Is(err, syscall.ECONNREFUSED)`（含 `*net.OpError` 包装）立即推进下一候选，可用 `WithFastFailureClassifier` 扩展。
- `types.go` / `options.go`：`Address`、`Family`、`DialError`（含每个候选的 `AttemptError`，并 `Unwrap() []error`）与全部 `Option`。

```go
import happyeyeballs "prescreen.local/ps-62a2678b6a"

engine := happyeyeballs.New(
    happyeyeballs.WithResolutionDelay(50*time.Millisecond),
    happyeyeballs.WithConnectionAttemptDelay(250*time.Millisecond),
    happyeyeballs.WithMaxConsecutiveSameFamily(1),
)
conn, err := engine.DialContext(ctx, "tcp", "proxy.example:443")
```

测试与校验：

```sh
go vet ./...
go test ./... -race -count=1
```

规定的三类验证场景均为确定性假替身测试（不依赖真实网络）：`TestScenario_IPv6BlackholeTimeoutFailover`（IPv6 黑洞按交错延迟切换 IPv4 并取消黑洞尝试、赢家连接可读写）、`TestScenario_LateAAAA_RushSuppression`（A 先到、AAAA 在 Resolution Delay 窗口内晚到则抑制 IPv4 抢跑且首拨为 IPv6；超窗则按时回落 A 并取消未决 AAAA 查询）、`TestScenario_ConcurrentCancelReclamation`（多尝试在途时首个成功，其余上下文取消且所有遗留句柄被 `Close` 回收）。另有 `TestScenario_ECONNREFUSED_ImmediateAdvance`、全拒绝错误聚合、父上下文取消、RFC 6724/交替排序、选项夹取与 30 次双族合并回归测试；`TestRealNet*` 在允许 socket 的环境中走真实 `net` 适配器做端到端 TCP 验证，在禁止 `socket()` 的沙箱中自动跳过。
