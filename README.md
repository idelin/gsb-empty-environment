# quorum — 确定性复制块存储控制器（零外部依赖 Go 包）

`prescreen.local/ps-df67985bba/quorum` 是一个可导入的 Go 包（仅使用标准库），
面向 3 或 5 副本的同步复制组，实现：

- 单调 `epoch`（任期/纪元）+ 每主逻辑序列号 `seq`，块版本按 `(epoch, seq)` 全序；
- N/2+1 写仲裁；每个副本持久化 `promised_epoch` 与每逻辑块
  `(last_epoch, last_seq, crc32c, data)`（`Record{Epoch, Seq, CRC32C, Data}`）；
- 租约围栏：请求携带的 `epoch < promised_epoch` 时副本**立即拒绝**并返回最新 epoch
  （`FenceError.LatestEpoch`），不触碰状态；
- 主切换 `Prepare(new_epoch)`：新主向多数派收集已提交/未决写集合，按最高
  `(epoch, seq)` 合并，先把缺失条目补齐到多数派，恢复完成前拒绝新写；
- 强一致读修复：读收集多数派版本，出现分歧时把最高版本 `Append` 回落后副本并等待
  修复仲裁，绝不返回过期值；
- 故障注入传输层 `FaultTransport`：丢包（脚本/种子概率）、乱序（随机延迟）、
  分区（有向谓词）、延迟区间、报文滞留（Hold）、副本重启（保留持久 Store）；
- 单线程离散事件模拟 `Cluster`（确定性种子、堆事件队列）与寄存器线性一致性
  检查器 `CheckRegister`（Wing-Gong DFS + 实时序剪枝 + 记忆化）。

## 目录

| 文件 | 职责 |
| --- | --- |
| `quorum/types.go` | `NodeID/BlockID/Version/Record`、CRC32C(Castagnoli)、`FenceError` |
| `quorum/store.go` | `Store` 接口、`MemoryStore`、原子落盘的 `FileStore`（JSON+rename） |
| `quorum/messages.go` | `Request/Response` RPC 消息与 `Config`（N、Quorum、租约/超时） |
| `quorum/node.go` | 副本侧 `HandleRequest` epoch 围栏闸、Append/Read/Prepare 处理、RPC 重传 |
| `quorum/flows.go` | 客户端写仲裁流、多数派读与读修复状态机、租约校验 |
| `quorum/prepare.go` | `Prepare(new_epoch)` 收集、最高版本合并、恢复多数派复制、开放新写 |
| `quorum/transport.go` | `Transport` 接口与故障注入 `FaultTransport` |
| `quorum/cluster.go` | 确定性事件循环、`Cluster`（提交/等待/分区/愈合/重启/追踪） |
| `quorum/linearize.go` | 寄存器历史线性一致性检查器与 `ClusterHistory` 适配 |
| `quorum/*_test.go` | 单元测试、确定性场景测试、多种子故障浸泡与压力测试、Example |

## 快速开始

```go
import "prescreen.local/ps-df67985bba/quorum"

c := quorum.NewCluster(3, quorum.FaultPolicy{}) // 3 副本、完美网络；5 副本传 5
_ = c.BootstrapLeader("n0", 1)                  // 初始主，epoch=1

w := c.Write("n0", "vol-1/blk-0", []byte("hello"))
// w.Ok == true, w.Version == Version{Epoch:1, Seq:1}

r := c.Read("n0", "vol-1/blk-0")                // 多数派读 + 自动读修复
// r.Data == "hello"

_ = c.Failover("n1", 2)                          // 主切换：Prepare(epoch=2)
c.WaitPrepare(2, quorum.DefaultMaxSteps)
// c.LeaderReady("n1") == true（恢复并补齐多数派后才开放写）

w2 := c.Write("n1", "vol-1/blk-0", []byte("after-failover"))
// w2.Version.Epoch == 2
```

并发操作可先批量 `SubmitWrite/SubmitRead` 再 `WaitOps`，由事件队列按确定性顺序
交错执行；故障策略示例：

```go
policy := quorum.FaultPolicy{
    Seed: 20261202, MinDelay: 1, MaxDelay: 6, DropChance: 0.08,
}
c := quorum.NewCluster(5, policy)
c.PartitionIsolate("n4") // 分区隔离
c.Heal()                 // 愈合
c.Restart("n2")          // 副本重启（同一 Store，promised_epoch/记录保留）
```

`FileStore` 让 `promised_epoch` 与块记录跨进程重启保留：

```go
st0, _ := quorum.OpenFileStore("/var/lib/quorum/n0.state")
st1, _ := quorum.OpenFileStore("/var/lib/quorum/n1.state")
st2, _ := quorum.OpenFileStore("/var/lib/quorum/n2.state")
c := quorum.NewClusterWithStores(quorum.DefaultConfig(3), quorum.FaultPolicy{},
    map[quorum.NodeID]quorum.Store{"n0": st0, "n1": st1, "n2": st2})
```

## 验证

```bash
go build ./...
go vet ./...
gofmt -l quorum
go test ./... -count=1      # 全部确定性场景
go test -race ./quorum/      # 竞态检测
```

关键测试：

- `TestFenceGateRejectsStaleEpochImmediately`：低 epoch 请求被立即拒绝并返回最新 epoch；
- `TestDualMasterConcurrentWrites`（N=3/5）：双主并发，旧主 epoch-1 延迟写被围栏
  拒绝（`FenceError.LatestEpoch=2`），新主 epoch-2 写提交，`CheckRegister` 判定
  成功历史线性一致，所有副本收敛到 `(2, 最高 seq)`；
- `TestPrepareRecoversPendingWriteAndFencesOldRetry`：Prepare 收集旧主仅本地存在的
  未决写并按原 `(epoch, seq)` 版本补齐多数派，旧重试随后被围栏；
- `TestPrepareRecoverySelectsHighestCollected`：确定性链路延迟制造乱序，恢复选择
  Prepare 多数派集合中的最高 `(epoch, seq)`；
- `TestReadRepairDivergence`（N=3/5）：落后副本进入读仲裁，读修复把最高版本写回并
  返回正确值，二次读不再修复；
- `TestDeterministicFaultSoak` 与 `TestDeterministicMultiSeedStress`：固定种子下
  丢包/延迟/乱序/分区/重启 + 多次主切换，逐块历史通过线性一致性检查且最终收敛；
- `TestFileStoreClusterReopen`：文件持久化跨“进程重启”后经 Prepare 恢复。

## 一致性要点

- 写提交点为 leader 本地落盘 + 至少 `Quorum-1` 个副本 Append 确认（`Quorum=N/2+1`）；
- Prepare 仲裁集（候选自身 + `Quorum-1` 个 ACK）与任意写提交集相交，因此已提交
  数据一定被某次 Prepare 收集；恢复只采用合并集合中每块最高 `(epoch,seq)`；
- epoch 围栏在所有 RPC 入口、任何状态变更之前执行；更高 epoch 的请求会持久化
  `promised_epoch` 并使旧主降级，形成租约/任期围栏；
- 读仲裁的最高版本必不旧于已提交版本（仲裁交集）；分歧时修复到多数派后才返回。
