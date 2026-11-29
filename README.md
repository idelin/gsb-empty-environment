# 持久化工作流重放与状态机

零外部依赖 Go 包，提供 Temporal / Cadence 风格的严格确定性重放、版本补丁门、活动超时重试和级联取消。模块内根包名称为 `workflow`。

## 事件与重放

`History` 是并发安全的追加型事件日志。`Append` 自动分配单调事件 ID，`Events`/`Snapshot` 返回深拷贝；`WithEvent` 返回追加后的新历史。

```go
history := workflow.NewHistory()
_ = history.Append(workflow.Event{
    Type:         workflow.EventTypeActivityTaskScheduled,
    ActivityID:   "charge",
    ActivityType: "Charge",
})
_ = history.Append(workflow.Event{Type: workflow.EventTypeWorkflowExecutionCompleted})

err := workflow.Replay(history, func(ctx *workflow.WorkflowContext) error {
    if err := ctx.ScheduleActivity("Charge", "charge"); err != nil {
        return err
    }
    return ctx.CompleteWorkflow()
})
```

重放器按决策事件顺序严格核对命令类型、活动类型/ID、Timer ID、子工作流类型/ID、取消目标、Signal 名称/目标以及终止类型。错序、缺失或多余命令返回可被 `errors.Is(err, workflow.ErrNonDeterministicWorkflow)` 识别的 `*NonDeterministicError`，并锁死后续命令，防止静默分叉。

## 版本补丁门

```go
version, err := ctx.GetVersion("new-charge-path", 1, 2)
if err != nil {
    return err
}
if version == workflow.DefaultVersion {
    // 老历史：走旧分支，且不会写入 Marker
}
```

- 新执行：首次调用记录一次 `MarkerRecorded(changeID, maxSupported)`。
- 有 Marker 重放：返回历史版本并校验 `[minSupported, maxSupported]`。
- 无 Marker 老历史：返回 `DefaultVersion (-1)`，不写 Marker，也不消耗当前事件。
- 同一 `changeID` 多次调用：返回首次结果，不重复写 Marker。

## 活动超时与重试

```go
activity := workflow.NewActivityExecutionAt(workflow.ActivityOptions{
    ActivityID:             "charge",
    ActivityType:           "Charge",
    ScheduleToStartTimeout: 10 * time.Second,
    StartToCloseTimeout:    time.Minute,
    ScheduleToCloseTimeout: 5 * time.Minute,
    HeartbeatTimeout:       15 * time.Second,
    RetryPolicy: workflow.RetryPolicy{
        InitialInterval:    time.Second,
        BackoffCoefficient: 2,
        MaxAttempts:        4,
        NonRetryableErrors: []string{"ValidationError"},
    },
}, startedAt)
```

四种超时独立计时，`CheckTimeout`/`Tick` 选择实际最早到期的超时。`Heartbeat(details)` 同时续命并保存断点；重试后的尝试保留最新心跳详情。`NonRetryableError`、`RetryPolicy.NonRetryableErrors` 或尝试次数耗尽会立即进入终态。

## 取消与补偿

`WorkflowContext` 实现 `context.Context`。取消会向已注册活动与子工作流传入各自的 `CancellationType`：

- `TRY_CANCEL`：发出取消请求后父流程可继续。
- `WAIT_CANCELLATION_COMPLETED`：`WaitForCancellation` 阻塞到子操作确认终态。
- `ABANDON`：父流程立即放弃等待。

取消后通过断开式上下文执行补偿：

```go
ctx.RequestCancel()
cleanup := ctx.DisconnectedContext()
if err := cleanup.ScheduleActivity("RollbackCharge", "rollback-charge"); err != nil {
    return err
}
```

`DisconnectedContext()` 的取消生命周期与父作用域隔离，但仍复用同一确定性重放器，因此补偿命令继续参与严格事件顺序校验。

## 验证

```sh
go test -race ./...
go vet ./...
```

测试覆盖错序/缺失/多余命令、版本门四分支、心跳超时重试与断点继承、不可重试失败、取消等待及断开式补偿。
