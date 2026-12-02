云平台可观测性告警分发网关（Alertmanager 风格）需将海量带多维标签的告警按深度优先路由树匹配至多个值班接收组，并在分组等待窗（`group_wait`）、组内增量间隔（`group_interval`）与重复提醒间隔（`repeat_interval`）间精准聚合通知，一旦 `continue` 兄弟路由穿透、正则负匹配或全量恢复（Resolved）状态判断出错，就会漏发紧急告警或制造通知风暴。请为告警分发服务实现可导入的 Go 路由树与分组通知状态机包（仅用标准库）。包需实现支持 `=`/`!=`/`=~`/`!~` 标签匹配器的递归路由树（子路由继承父路由默认 `group_by` 与时间参数，`continue=false` 命中首个匹配分支即停止，`continue=true` 继续匹配后续兄弟分支并允许单告警同时进入多接收组）；在每个 `(receiver, group_key)` 分组内由可注入虚拟时钟驱动 `group_wait` 首次攒批、`group_interval` 增量变更通知（新增/恢复告警）与 `repeat_interval` 周期重发，并支持动态静音（Mute Time Intervals）推迟非紧急通知而不丢失状态。通过复杂 `continue` 分叉路由、增删抖动与时钟推进仿真验证零漏发与精确节流。

---

## 实现交付

- `alertgw/`：仅依赖标准库的可导入包 `prescreen.local/ps-9e13c27f6b/alertgw`。
  - `matcher.go`：`=`/`!=`/`=~`/`!~` 匹配器（正则全锚定）与 `ParseMatcher`。
  - `route.go`：递归 DFS 路由树、`continue` 兄弟穿透、祖先 `group_by`/时间/静音继承与 `GroupKey`。
  - `dispatcher.go` / `notifier.go` / `alert.go` / `clock.go` / `mute.go`：`(receiver, group_key)` 分组状态机、可注入 `Clock`/`VirtualClock`、三窗口计时、全量 Resolved 排空与重开、Mute Time Intervals 与动态静音、紧急旁路。
  - `simulation_test.go`：复杂 `continue` 分叉 + 增删抖动 + 200 秒虚拟时钟仿真，断言 11 组 36 条通知的精确时间线与零漏发/节流/静音不变量。
- `cmd/sim/main.go`：可运行仿真，打印完整时间线并校验全部不变量，违例时退出码非零。
- `alertgw/README.md`：API 用法与语义说明。

验证命令：

```sh
go test -count=1 ./...            # 28 个测试（含 Example 与端到端仿真）
go test -race -count=1 ./...      # 并发安全
go run ./cmd/sim                  # 仿真时间线 + 不变量校验（SIMULATION OK）
```
