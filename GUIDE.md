# Go 周期任务调度引擎

模块路径 `prescreen.local/ps-59d261043b`（`go 1.22`，零外部依赖，仅用标准库；`cron` 包通过 `_ "time/tzdata"` 内嵌 IANA 时区数据）。

## 包结构

- `cron`：标准 5 字段 Cron 解析与 DST 安全的触发时刻计算。
- `sched`：作业模型、持久化存储与租约抽象、调度器、并发/Misfire 策略、虚拟时钟。

## Cron 语法与语义

- 字段顺序：`minute hour day-of-month month day-of-week`，支持 `*`、`,`、`-`、`/` 步长。
- 名称：月份 `JAN..DEC`（含全称）、星期 `SUN..SAT`（含全称），大小写不敏感；`7` 等价周日；`?` 等价 `*`。
- 日期边界：
  - 闰年 2 月 29 日按真实历法枚举（覆盖 2028/2032、2000 世纪闰年、2100 非闰年导致的 8 年间隔）。
  - `31` 等日期只在真实存在该日的月份触发；`L` 表示月末、`L-N` 表示倒数第 N 天。
  - `FRI#3` 表示某月第三个周五。
  - `dom` 与 `dow` 同时被限制（都不是 `*`）时采用标准 Cron 的 OR（并集）语义；仅其一时按受限字段匹配。
- DST 处理（`cron.GapPolicy`，`cron.NewSchedule(expr, loc, gap)`，默认零值为 `GapShift`）：
  - `GapShift`：春季跳变中不存在的本地分钟按缺口时长顺延到跳变后同相位有效时刻。例如 `America/New_York` 2026-03-08 的 `02:30`（时钟 02:00→03:00）解析为 `2026-03-08T07:30:00Z`（本地 `03:30 EDT`）；不同缺口分钟保持各自偏移，槽位不合并。
  - `GapSkip`：不存在的槽位直接跳过，下一个有效 Cron 分钟正常触发。
  - 秋季回拨的重复本地时刻规范化为**首次发生**的绝对时刻：纽约 2026-11-01 `01:30` → `2026-11-01T05:30:00Z`（`01:30 EDT`），第二次 `06:30Z` 被抑制，因此同一墙钟分钟绝不双发。
  - 解析算法：候选偏移自洽校验（探测 `time.Zone` 偏移并做往返字段比对）区分正常/歧义/缺口；失败时用 UTC 分钟网格扫描兜底。
- `Schedule.Next(after)` 返回严格晚于 `after` 的下一个规范槽位；`Schedule.SlotsBetween(start, end)` 返回 `start < At <= end` 的去重、按 `At` 排序的 `[]Slot`（`Slot.At` 为 UTC 规范时刻，`Slot.Kind` 标记 Normal/AmbiguousFirst/GapShifted）。

## 调度器与策略

```go
import (
    "context"
    "time"

    "prescreen.local/ps-59d261043b/cron"
    "prescreen.local/ps-59d261043b/sched"
)

clock := sched.NewVirtualClock(time.Date(2026, 5, 1, 9, 0, 0, 0, time.UTC)) // 生产用 sched.SystemClock{}
engine, err := sched.New(sched.Config{
    Clock:   clock,
    Jobs:    sched.NewMemoryJobStore(),    // 或 sched.NewFileJobStore(dir)
    Leases:  sched.NewMemoryLeaseStore(),  // 多副本共享同一租约后端
    Handler: sched.HandlerFunc(func(ctx context.Context, job *sched.Job, slot cron.Slot) error {
        _ = slot.At // 规范触发时刻；与 job.ID 组成唯一租约键
        return nil
    }),
    OwnerID: "replica-1",
    LeaseTTL: 30 * time.Second,
})
if err != nil { panic(err) }
defer engine.Close()

_ = engine.AddJob(context.Background(), &sched.Job{
    ID: "sync-orders", CronExpr: "*/15 * * * *", Timezone: "Asia/Shanghai",
    Concurrency: sched.ConcurrencyForbid,                 // Allow | Forbid | Replace
    Misfire:      sched.MisfireCatchUpAllWithLimit,       // SkipAll | FireOnceNow | CatchUpAllWithLimit
    CatchUpLimit: 64,
    Enabled:      true,
})
go engine.Run(context.Background(), time.Second)
```

语义要点：

- 每个 `Tick` 从作业水位 `Job.State.Watermark` 计算窗口 `(watermark, now]` 内的全部规范槽位。窗口只有 1 个槽位时视为持续运行中的正常实时触发（不受 misfire 策略影响）；一次积累多个槽位视为宕机/分区恢复批次，按 misfire 策略生成实例：
  - `SkipAll`：整批跳过，水位推进到最新槽位。
  - `FireOnceNow`：仅为最新一个错失槽位立即执行一次。
  - `CatchUpAllWithLimit`：按时间从旧到新，每轮最多派发 `CatchUpLimit` 个；超出时水位停在本批最后一个槽位，后续 `Tick` 继续排空，最终补齐全部槽位。
- 每个待执行槽位以 `SlotKey{JobID, ScheduledAt}` 调用 `LeaseStore.ClaimSlot` 原子认领：同一键全局只有一个赢家；已完成槽位永久不可再领；未过期活跃租约互斥；过期租约可重领（`Attempts` 递增、换新 token）。多调度器副本共享 `JobStore`/`LeaseStore` 时，同一触发槽位至多执行一次。
- 并发策略在调度器进程内强制执行：`Allow` 允许重叠；`Forbid` 在有活跃运行时抑制新槽位（报告 `concurrency_forbid`，租约标记完成）；`Replace` 取消旧运行的 context 并立即启动新运行（Handler 应响应 `ctx.Done()`）。
- 持久化：`FileJobStore` 将全部作业与水位以 JSON 原子 rename 落盘（`jobs.json`），重开即可恢复水位；`LeaseStore` 是抽象接口，生产可实现为 Redis `SET key token NX PX ttl` 或带 `UNIQUE(job_id, scheduled_at)` 约束的数据库表，`MemoryLeaseStore` 是带互斥锁的参考实现。
- 测试工具：`sched.VirtualClock`（`Now/Advance/Set`，并发安全）；测试内可用 `scriptedHandler`（见 `sched/scheduler_test.go`）构造阻塞/取消场景。

## 测试

```bash
gofmt -l .
go vet ./...
go test -race -count=1 ./...
```

现有测试覆盖：

- `cron`：解析合法/非法表达式；步进与区间；闰年/世纪年；月末 `L`/`L-N`/`31`；dom/dow 并集；星期别名与 `#`；边界窗口。
- `cron` DST：纽约秋回重复 `01:30` 仅首次 `05:30Z` 触发且 `Next` 不重复；纽约春跳 `02:30` 顺延 `07:30Z` 与 `GapSkip`；柏林春/秋、悉尼春跳、上海无 DST 的精确时刻；六个 DST 窗口 × 多种表达式与独立分钟扫描暴力参考做差分。
- `sched`：三种 misfire 策略与 limit 分批排空；`Forbid` 抑制重叠、`Allow` 真并发、`Replace` 取消旧运行；64 协程同键原子抢租仅 1 赢家；4 副本并发 `Tick` 三个槽位共执行 3 次；虚拟时钟跨纽约 DST 的端到端零双发与跨春跳补跑集合与计算器一致；`FileJobStore` 重开模拟宕机恢复、水位/策略持久化与第三副本幂等；`Run` 心跳循环冒烟；外部包 `ExampleScheduler_recovery`。
