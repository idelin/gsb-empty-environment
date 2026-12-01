为服务网格控制面实现可导入的 Go xDS Delta（增量发现协议）配置编排与分发包（零外部依赖），管理多数据面代理实例对 CDS、EDS、LDS、RDS 四类资源的按需订阅、版本依赖与 ACK/NACK 事务状态。控制面维护全局配置图，仅当某代理引用的全部跨类型依赖（如 LDS 引用 RDS、RDS 引用 CDS、CDS 引用 EDS）在目标版本号上全部就绪（Reference Integrity）时才生成原子增量下发批次，防止下发悬空引用导致数据面流量黑洞；对于通配符订阅与显式资源名订阅共存的场景，须正确计算新增、更新与 removed_resources 集合。每个连接维护独立的 nonce 队列与每资源已确认版本：收到过期 nonce 的 ACK 必须忽略，收到 NACK 时保留上次已确认版本、记录错误详情并仅在对应资源版本推进或依赖变更后重试下发，避免无限 NACK 风暴。通过并发 -race 测试覆盖引用完整性栅栏、通配与显式混合退订、NACK 退避及千级代理增量扇出一致性。

## 实现位置

- `xdsdelta/types.go`：CDS/EDS/LDS/RDS、Delta 请求/响应、批次、完整性报告与连接视图。
- `xdsdelta/graph.go`：并发安全的全局配置图、依赖反向索引、传递依赖完整性栅栏和版本指纹。
- `xdsdelta/subscription.go`：`*` 通配订阅与显式资源名订阅的增量集合运算。
- `xdsdelta/planner.go`：新增/更新/`removed_resources` 差分、原子批次规划和 NACK 退避判定。
- `xdsdelta/connection.go`：每连接独立 nonce 队列、每资源 ACK/Sent/Failed 版本与错误记录。
- `xdsdelta/engine.go`：连接注册、Delta 请求处理、ACK/NACK 状态迁移、单连接与 `FlushAll` 千级扇出。

包只使用 Go 标准库，导入路径为 `prescreen.local/ps-41b3ae5baa/xdsdelta`。

## 典型流程

```go
engine := xdsdelta.NewEngine(
    xdsdelta.WithClock(fakeClock),
    xdsdelta.WithBackoffPolicy(xdsdelta.BackoffPolicy{
        Initial: 10 * time.Millisecond,
        Max:     time.Second,
        Factor:  2,
    }),
)

engine.Graph().Put(xdsdelta.Resource{
    Type: xdsdelta.TypeEDS, Name: "backend", Version: "eds-v1",
    Content: []byte("..."),
})

conn, _ := engine.ConnectID("agent-0001", "node-0001")
_, _ = engine.ApplyRequest(conn.ID, xdsdelta.DeltaRequest{
    Type:      xdsdelta.TypeLDS,
    Subscribe: []string{"listener-http", xdsdelta.WildcardName},
})

batch, err := engine.Flush(conn.ID)
if err != nil {
    var integrityErr *xdsdelta.IntegrityError
    if errors.As(err, &integrityErr) {
        // 依赖目标版本尚未全部就绪：整批 withheld，不产生悬空引用。
    }
}

for _, response := range batch.Responses {
    _, _ = engine.ApplyRequest(conn.ID, xdsdelta.DeltaRequest{
        Type:  response.Type,
        Nonce: response.Nonce,
    })
}
```

NACK 时传入非空 `Error`；引擎保留该资源的 `AckedVersion`，记录错误和失败次数。相同资源与依赖闭包未变化时重复 `Flush` 不会重发；资源版本或依赖闭包变化后，按指数退避生成新 nonce 重试。过期、未知或已终结的 nonce 会被标记为 `StaleNonce` 并忽略事务结果。

## 验证

```bash
gofmt -w xdsdelta/*.go
go vet ./...
go test ./...
go test -race -count=3 ./...
```

测试覆盖：

- `TestReferenceIntegrityFence`：LDS→RDS→CDS→EDS 逐层就绪、精确版本不匹配和整链 v2 原子切换。
- `TestWildcardExplicitMixedDelta`：通配与显式共存、新增/更新/移除、通配退订后保留显式集合。
- `TestStaleNonceAndNACKBackoff` 与 `TestNACKDependencyChangeBackoff`：过期 nonce、NACK 保留 ACK 版本、指数退避和依赖变更重试。
- `TestNACKRemovalBackoff`、`TestGraphDeleteProducesRemovedDelta`：删除与退订的 `removed_resources` 事务。
- `TestThousandProxyDeltaFanoutConsistency`：1000 个代理首轮与 v2 增量扇出、nonce 唯一性和并发 ACK 一致性。
- `TestConcurrentDeltaRace`：128 个代理并发 Flush/ACK、图更新与快照读取的 race 压力测试。
