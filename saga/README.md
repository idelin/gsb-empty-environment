# saga — 持久化 Saga 状态机（Go 标准库）

可嵌入微服务编排引擎的 Saga 包：DAG 并行编排、三类步骤语义、预写执行日志、
确定性幂等键、并发失败的严格逆序补偿、崩溃/截断后日志重放收敛。仅依赖 Go
标准库。

```go
import "prescreen.local/ps-c5612ade5a/saga"
```

## 模型

- `saga.Step` 组成 DAG（`DependsOn` 为边），`saga.NewGraph` 做唯一 ID、未知依赖、
  环、Pivot 路径与枢轴后类型校验。
- 三种标记：
  - `KindCompensatable`：普通步骤，必须提供 `Forward` 与 `Compensate`；
  - `KindPivot`：枢轴事务，每条路径至多一个；提交成功即越过不归点；
  - `KindRetriable`：枢轴后的必达步骤，只向前重试到成功。
- `saga.FileLog` 是 fsync 的 JSON-lines WAL；`saga.MemoryLog` 供测试/自定义存储。

## 执行协议

- 每次动作前先追加 `STEP_STARTED`（含 `idem_key`），动作后追加
  `STEP_SUCCEEDED` / `STEP_FAILED`；Saga 级另有 `SAGA_STARTED`、
  `SAGA_COMPENSATING`、`SAGA_COMPLETED`、`SAGA_COMPENSATED`。
- 幂等键 `saga.IdempotencyKey(sagaID, stepID, phase)` 仅由
  `(sagaID, stepID, phase)` 决定，重试与崩溃重放复用同一键，下游据此去重。
- 正向调度为动态就绪的并发协调器；首个未越枢轴的确定性失败触发取消：停止
  新调度、取消在途分支并排空到终态（取消/超时/`ErrOutcomeUnknown` 记为
  `uncertain`）。随后按拓扑序逆序，对所有 `SUCCEEDED`/`STARTED`/`UNCERTAIN`
  的 `Compensatable` 步骤串行补偿。
- Pivot 已成功后，任何失败只做向前重试，绝不补偿。
- `Run` 每次先从日志重建状态机；崩溃后用新 `saga.Engine` 打开同一日志再次
  `Run` 即可精准续跑，直到 `COMPLETED` 或 `COMPENSATED`。已终态的 Saga 重入
  为 no-op。
- `FileLog` 打开时会修复尾部残行（torn write），扫描时也跳过无法解析的尾行。

## 测试

```bash
go test ./saga/ -v
go test -race ./...
go test ./saga/ -count=30   # 混沌/时序稳定性
```

覆盖：并发分支中途失败的严格逆序补偿与日志先后顺序、Pivot 失败触发回滚、
越过 Pivot 禁止回滚（含 Retriable 重试计数）、多种子随机 WAL 边界崩溃重放
收敛（完成路径与补偿路径）、截断日志恢复、父上下文取消恢复、幂等键确定性与
超时重放的效果去重、终态幂等重入、图/配置校验。
