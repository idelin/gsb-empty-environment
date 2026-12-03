数据库服务端在使用 Prepared Statement 缓存执行计划时，若首次绑定参数命中的是仅占 0.1% 行的冷门值而缓存了 Index Nested Loop 计划，后续绑定占 90% 行的热门参数沿用同一缓存计划就会发生灾难性性能退化（Parameter Sniffing Trap）。请为查询优化前端实现可导入的 Go 自适应计划缓存与反馈降级路由包（仅用标准库）。包需实现：1）结合绑定参数值在各列直方图（Equi-Height + MCV）估算的选择率区间与历史计划实际执行基数反馈（Runtime Feedback Cardinality）进行计划敏感度判定（Plan Stability Check）；2）对高度参数敏感语句支持多计划槽位共存（例如按选择率桶分为低选择率索引计划与高选择率散列/全扫计划，上限受 LRU 内存配额约束）；3）当某次运行实际扫描行数与编译期预估偏离超过阈值且超出安全回退成本上限时，记录计划失效代次并在表统计信息更新或 Schema 变更事件到达时原子淘汰对应缓存条目。通过冷热参数交替绑定、计划退化反馈切换与表统计更新原子失效测试验证性能稳定性。

## 实现说明

实现位于 `adaptiveplan/`，包路径为 `prescreen.local/ps-ff459d12c6/adaptiveplan`，仅使用 Go 标准库。

- `selectivity.go`：Equi-Height 桶、MCV、跨数值类型比较和选择率区间估算。
- `statistics.go`：线程安全的表行数与列直方图注册表，支持统计信息整体替换和代次。
- `feedback.go`：运行时扫描基数样本、EWMA 基数与偏差聚合。
- `stability.go`：`CheckPlanStability` 合并直方图区间、MCV 倾斜、桶多样性和反馈漂移。
- `plan.go`：计划描述、成本模型、`Planner` 接口及低选择率 IndexNestedLoop / 中选择率 IndexScan / 高选择率 HashJoin 或 FullScan 路由。
- `cache.go`：按 `statement + selectivity bucket` 共存的计划槽、全局 LRU 内存配额、反馈降级路由、失效代次和表/Schema 原子淘汰。
- `cache_test.go`：冷热交替、900 倍反馈退化切换、统计更新原子失效、Schema 范围失效、LRU 配额和并发 race 测试。

## 快速使用

```go
stats := adaptiveplan.NewStatistics()
stats.UpdateTableStats("orders", 1_000_000, &adaptiveplan.ColumnHistogram{
    Table: "orders", Column: "status", TotalRows: 1_000_000,
    MCVs: []adaptiveplan.MCVEntry{
        {Value: "hot", Rows: 900_000, Selectivity: 0.9},
        {Value: "cold", Rows: 1_000, Selectivity: 0.001},
    },
})

cache := adaptiveplan.NewCache(stats, adaptiveplan.DefaultConfig())
statement := adaptiveplan.Statement{
    Key:    "orders_by_status",
    Tables: []string{"orders"},
    Parameters: []adaptiveplan.ParameterSpec{
        {Name: "status", Table: "orders", Column: "status", Operator: adaptiveplan.OpEqual},
    },
}

route, err := cache.Route(statement, adaptiveplan.Bindings{"status": "cold"})
if err != nil {
    panic(err)
}

decision, err := cache.Observe(adaptiveplan.ExecutionReport{
    PlanKey:              route.SlotKey,
    EstimatedScannedRows: route.Plan.EstimatedScannedRows,
    ActualScannedRows:    1_000,
    Cost:                 route.Plan.EstimatedCost,
})
if err != nil {
    panic(err)
}
_ = decision

// ANALYZE / stats publication or DDL event:
stats.UpdateTableStats("orders", 1_000_000, updatedHistogram)
record := cache.InvalidateTable("orders", adaptiveplan.InvalidationStatsUpdated, "ANALYZE orders")
_ = record
```

自定义优化器可通过 `adaptiveplan.WithPlanner(planner)` 注入 `Planner` 实现；`Config` 可调整选择率桶阈值、偏差阈值、安全成本上限、反馈保留数和 LRU 内存配额。

## 验证

```bash
go test ./... -count=1
go test -race ./adaptiveplan -count=1
go vet ./...
```
