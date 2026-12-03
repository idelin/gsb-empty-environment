现代数据报传输协议在路径中间设备静默丢弃 ICMP Packet Too Big（PTB）报文形成 MTU 黑洞时，须按照 RFC 8899（Datagram Packetization Layer Path MTU Discovery, DPLPMTUD）通过带内探测报文主动探测并动态收敛安全 PMTU。请为数据报传输栈实现可导入的 Go DPLPMTUD 路径 MTU 状态机包（仅用标准库）。包需完整实现规范定义的五态转换（`DISABLED -> BASE -> SEARCH -> SEARCH_COMPLETE -> ERROR`）、区分非探测数据丢失与探测包连续失联（`MAX_PROBES` 计数耗尽）、对带内 ICMP PTB 报文执行防伪造范围校验（仅接受 `MIN_PMTU <= PTB_MTU < current_PLPMTU` 的合法缩小信号并立刻回退状态）、实施二分化/步进式 `PROBED_SIZE` 候选探索以及定期 `PMTU_RAISE_TIMER` 重新探测上探恢复，确保任何时候有效 `MPS` 绝不跌破最小保障值或引发黑洞卡死。通过中间黑洞突然缩小 MTU、伪造超大 PTB 拦截与探测恢复上探测试验证鲁棒性。

## dplpmtud 包

实现位于 `dplpmtud/`，仅依赖标准库，导入路径为
`prescreen.local/ps-2bc4ac5636/dplpmtud`。

- 五态状态机：`StateDisabled`、`StateBase`、`StateSearch`、
  `StateSearchComplete`、`StateError`，转换语义对应 RFC 8899 §5.5。
- 探测失联与数据丢失分离：探测包需连续 `MAX_PROBES` 次失败才缩小搜索
  范围或进入 `ERROR`；`DataLost` 仅触发带内 Black Hole Probe，不直接
  修改任何 PLPMTU 变量。
- PTB 防伪造：`HandlePTB` 仅接受 `MIN_PLPMTU <= PTB_MTU < 当前可缩小
  上界`（SEARCH 中为 `PROBED_SIZE`，其余为有效 PLPMTU），超大或低于
  下限的报文返回 `ErrInvalidPTB` 且不改变状态。
- 候选探索：`SearchBinary`（二分中点）与 `SearchStep`（加法步进）。
- 定时器：`ProbeTimeout`、`PMTU_RAISE_TIMER`、`ERROR` 重试，由传输层
  事件循环调用 `Poll` 驱动（也可读取 `ProbeDeadline` 等截止时间）。
- MPS 保障：`CurrentMPS` 由有效 PLPMTU 减去头部开销得到并钳制在
  `MinMPS` 之上；`ERROR` 定时重试保证不会永久卡死。

最小集成：

```go
m, _ := dplpmtud.NewMachine(sender, dplpmtud.Config{
    MinPMTU: 1200, BasePMTU: 1200, MaxPMTU: 1500,
    HeaderOverhead: 48, MinMPS: 1152, MaxProbes: 3,
    ProbeTimeout: 10 * time.Second, RaiseTimer: 10 * time.Minute,
    Mode: dplpmtud.SearchBinary,
})
m.Enable()             // DISABLED -> BASE
m.ProbeAcked(size)     // 探测确认
m.ProbeLost(size)      // 或由 Poll 内部探测超时累计
m.DataLost()           // 非探测数据丢失 -> Black Hole Probe
m.HandlePTB(ptbMTU)    // 带内 PTB（经范围校验）
m.CurrentMPS()         // 任何时候 >= MinMPS
```

验证：`go test -race -cover ./...`，覆盖黑洞突然缩小、伪造 PTB 拦截、
`MAX_PROBES` 耗尽、`ERROR` 重试恢复与 `PMTU_RAISE_TIMER` 上探等场景。
