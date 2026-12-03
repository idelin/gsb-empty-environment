云原生存储 CSI Snapshotter 控制面负责协调命名空间级的 `VolumeSnapshot` 与集群级的 `VolumeSnapshotContent` 之间的动态创建、预配置静态绑定、`Retain`/`Delete` 回收策略以及被克隆 PVC 引用期间的防误删保护，一旦双向绑定引用校验（`BoundVolumeSnapshotContentName` 与 `VolumeSnapshotRef.UID`）、Finalizer 移除顺序或跨命名空间静态接管权限疏漏，就会引发物理存储卷快照泄漏或未授权跨租户数据窃取。请为 CSI 存储控制面实现可导入的 Go VolumeSnapshot 协调状态机包（仅用标准库）。包需实现：严格校验静态预绑定 `VolumeSnapshotContent` 必须双向指向目标 `VolumeSnapshot` 命名空间/名称/UID 防止越权偷绑、精确维护三类 Finalizer（`volumesnapshot-bound-protection`、`volumesnapshot-as-source-protection`、`volumesnapshotcontent-bound-protection`）的挂载与安全剥离顺序、遵循 `Delete` 与 `Retain` 策略在对象删除标记 `DeletionTimestamp` 出现后驱动底层 CSI DeleteSnapshot 重试直至成功再放行终结，以及禁止基于未 `ReadyToUse` 快照克隆新建 PVC。通过越权静态绑定阻断、并发克隆中删快照保护与底层 CSI 失败重试测试验证状态机安全。

## 实现

根目录 `package snapshotcoord` 是可导入的纯标准库状态机：

- `validation.go`：静态绑定双向校验，覆盖 namespace、name、UID 与 `BoundVolumeSnapshotContentName`。
- `coordinator.go`、`binding.go`、`clone.go`：静态接管、动态创建、克隆 PVC 与 Finalizer 审计事件。
- `snapshot_reconcile.go`、`content_reconcile.go`、`dynamic.go`：删除阶段顺序、`Delete`/`Retain` 策略和 CSI 调用。
- `retry.go`：CSI `DeleteSnapshot` 指数退避重试，成功或上下文取消前不释放保护 Finalizer。
- `store.go`：并发安全的 `MemoryStore`；生产环境可实现 `Store` 对接 Kubernetes API。
- `coordinator_test.go`：越权绑定、未就绪克隆、并发克隆删除、CSI 失败重试、Retain 和取消语义测试。

导入路径：

```go
import snapshotcoord "prescreen.local/ps-a8844c6ff8"
```

核心安全顺序为：克隆引用屏障（`volumesnapshot-as-source-protection`）→ Content 的 CSI 删除与 `volumesnapshotcontent-bound-protection` 剥离（`Retain` 不调用 CSI）→ `volumesnapshot-bound-protection` 最后剥离并终结 `VolumeSnapshot`。

## 验证

```bash
gofmt -w *.go
go vet ./...
go test ./... -count=1
go test -race ./... -count=1
```
