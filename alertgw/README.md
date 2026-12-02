# alertgw

Alertmanager 风格的 Go 路由树与分组通知状态机，仅依赖标准库。

- 标签匹配器：`=`、`!=`、`=~`、`!~`（正则按 Prometheus 约定全锚定 `^(?:...)$`），支持 `ParseMatcher` 解析配置风格表达式。
- 深度优先递归路由树：`continue=false` 命中首个匹配分支即停止；`continue=true` 继续匹配后续兄弟，单告警可进入多个接收组。
- 子路由继承最近祖先的 `group_by`、`group_wait`、`group_interval`、`repeat_interval` 与静音区间；根级缺省为 `group_by=[alertname]`、`30s/5m/1h`。
- 每个 `(receiver, group_key)` 一个分组状态机，由可注入 `Clock`（含确定性 `VirtualClock`）驱动：
  - `group_wait`：新组首次攒批，截止时刻锚定首条告警；
  - `group_interval`：首报后内容变更（新增/恢复/更新）开启聚合窗，窗内变更合并；
  - `repeat_interval`：无变更时按 `last_sent + repeat_interval` 周期重发；
  - 全量 Resolved 批次送达后分组排空，避免恢复通知风暴；再次 firing 会以新的 `group_wait` 周期重开。
- `MuteInterval`（绝对时间窗或按周/时分的循环区间，支持跨午夜）与 `WithMuteChecker` 动态静音：非紧急通知推迟到静音结束且状态不丢；`severity` 为 `critical/emergency/fatal/page/p0` 的紧急批次默认旁路静音（可用 `WithUrgentDetector` 覆盖）。

## 快速使用

```go
base := time.Date(2026, 12, 3, 12, 0, 0, 0, time.UTC)
clock := alertgw.NewVirtualClock(base)
rec := alertgw.NewRecordingNotifier()

root := &alertgw.Route{
    Name: "root", Receiver: "default",
    GroupBy: []string{"alertname"},
    Timing: alertgw.TimingConfig{
        GroupWait: 10 * time.Second, GroupInterval: 30 * time.Second,
        RepeatInterval: 120 * time.Second,
    },
    Children: []*alertgw.Route{
        {
            Name: "critical-api", Receiver: "api-oncall", Continue: true,
            Matchers: []alertgw.Matcher{
                alertgw.MustNewMatcher("severity", alertgw.OpEqual, "critical"),
                alertgw.MustNewMatcher("service", alertgw.OpEqual, "api"),
            },
        },
        {Name: "catch-all", Receiver: "default"},
    },
}

d := alertgw.NewDispatcher(root, clock, rec)
d.Ingest(alertgw.Alert{
    Fingerprint: "api-1",
    Labels:      alertgw.LabelSet{"alertname": "CPUHigh", "severity": "critical", "service": "api"},
    StartsAt:    base,
})
clock.Advance(10 * time.Second)
d.Tick(context.Background())

for _, n := range rec.Notifications() {
    fmt.Println(n.Receiver, n.Reason, len(n.Alerts))
}
```

真实时钟服务可使用 `d.Run(ctx, time.Second)` 周期驱动 `Tick`。

## 验证

```sh
go test ./...                       # 匹配器/路由/状态机/静音/端到端仿真
go test -run TestSimulation -v      # 复杂 continue 分叉 + 增删抖动 + 时钟推进仿真
go run ./cmd/sim                    # 打印仿真时间线并校验零漏发与精确节流
go test -race ./...                 # 并发安全
```

`simulation_test.go` 构造了包含 continue 分叉、`!~` 负匹配、嵌套继承、
抖动、全量恢复、重复节流与静音窗口的 200 秒虚拟时钟场景，断言 11 个
分组共 36 条通知的精确时刻/原因/快照，并校验节流间隔、最终状态覆盖
与静音边界。
