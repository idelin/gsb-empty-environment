持久化键值数据库在后台持续执行 Flush 与多层 Compaction 改写版本链表时，必须通过不可变 `SuperVersion` 视图管理每个活跃读迭代器和备份快照对底层 SST 数据文件的引用生命周期：每次合并提交原子生成新的 `VersionEdit` 并切换全局 `SuperVersion`，原有老版本关联的旧文件编号（`FileNumber`）一旦仍有尚未关闭的长程范围扫描迭代器或检查点持有引用，就绝不可被底层存储引擎物理 `Unlink` 删除；同时对于已确认无任何活跃版本引用的彻底废弃文件，直接触发全量同步截断大文件会拖垮固态盘尾延迟，必须交由速率受控的垃圾清道夫按字节配额分批清理（并支持磁盘水位告警时突破配额紧急放行回收），还要在重放故障崩溃前的 `VersionEdit` 流后准确揪出半途夭折未入表的孤儿幽灵文件（Orphan Files）。请为存储版本管理层实现可导入的 Go SuperVersion 引用追踪与安全清道夫包（仅用标准库）。包需实现：原子替换 `SuperVersion` 与按需延迟析构引用计数、增量 `VersionEdit` 编解码校验与启动全扫描孤儿文件识别（严禁误删正在写入或未提交清单里的活跃预分配号）、以及可调字节速率平滑清理队列。通过长读并发伴随十轮频繁合并零误删、崩溃半途截断孤儿清扫验证生命周期绝对安全。

## 实现：`superversion` 包

导入路径：`prescreen.local/ps-fa97b5e828/superversion`，仅依赖 Go 标准库。

- `VersionSet`：拥有 `MANIFEST` 编辑日志、文件号分配器和全局活跃引用计数；`Install` 先持久化并 `fsync` 编辑帧及目录，再原子切换全局 `SuperVersion`。
- `SuperVersion`：不可变文件视图，`Current()` 获取带引用的句柄，`Unref()` 释放；旧视图仅在最后一个长读/快照引用释放后才析构，其文件才可能进入回收队列。
- `VersionEdit`：自校验帧格式 `VEDI | 长度 | payload | CRC32C`，公开 `EncodeVersionEdit`、`DecodeVersionEdit`、`ReadManifestEdits`；启动重放严格校验序号链，半截帧自动截断。
- 预分配保护：`AllocateFileNumber` 登记活跃写入号，`FinishWrite`/`AbandonWrite` 解除；运行期孤儿扫描跳过 pending，崩溃后未提交号在重启全扫描中作为幽灵文件回收。
- `Scavenger`：单工人队列 + 令牌桶（`BytesPerSecond`、`ChunkSize`），按块 `Truncate` 平滑回收，避免大文件一次性同步截断；`SetEmergency(true)` 或 `HighWatermark` 回调触发时绕过配额直接释放空间。

### 快速验证

```sh
go test ./... -race -count=1
```

关键测试：`TestLongReadAcrossTenCompactionRounds`（8 路读者 + 十轮合并零误删）、`TestCrashRecoveryOrphanSweep`（半截清单 + 未提交预分配幽灵清扫）、`TestScavengerChunkedRateLimit` 与 `TestScavengerEmergencyBypass`。
