带认证加密的固定帧调度器准备增加持久恢复：掉线时可能不知道最后一帧是否已经发送。请为 Go 隔离执行宿主写可导入的恢复策略包。公开观察包含线路、时隙、帧长、重连请求及关闭结果；恢复选择只能依赖共同公开历史，不得由秘密任务的完成与否决定。每次实际密封绑定密钥代次、公开计划、槽号和事务摘要，结果不明时只能取回同一已密封帧，不得以同一 nonce 密封另一内容。宿主提供不完整持久回执和多个可能线路后继。判定是否存在在所有相容发送历史中均可完成的公开恢复策略，若有则最小化最坏额外帧数，并提供独立证书。小模型枚举丢确认、同槽换线、查到旧密文、秘密任务提前结束与两个隐藏状态分别有策略却没有共同首步的情况。

## 实现：`recovery` 包

导入路径：`formal.local/w01-f624f81e4d/recovery`。

- `types.go`：世界、动作、公开观察、密封绑定与错误哨兵。
- `model.go`：宿主转移语义；密封绑定 `(epoch, plan, slot, tx)`，同 nonce 二次密封返回 `ErrNonceReuse`，无密文重发返回 `ErrNoSealedFrame`。
- `belief.go`：信念状态（相容世界集合）与按公开观察分组的合法动作；`Action` 不含隐藏字段，策略结构上无法读取秘密任务状态。
- `planner.go`：迭代加深强规划，最小化最坏额外帧数；不可行时输出 `InfeasibleWitness`（含逐世界拒绝原因与单世界可解性）。
- `certificate.go`：JSON 证书与独立验证器；验证器重放模型转移、重算信念摘要、检查目标叶与 nonce 不变量，不依赖规划器。
- `scenarios.go`：五个小模型枚举（`ScenarioLostAck`、`ScenarioSameSlotSwitch`、`ScenarioOldCiphertext`、`ScenarioSecretEndsEarly`、`ScenarioNoCommonFirstMove`）。

### 用法

```go
entry, _ := recovery.ModelByName(recovery.ScenarioLostAck)
result := recovery.Solve(entry.Model)
cert, _ := recovery.BuildCertificate(entry.Model, result)
err := entry.Model.Verify(cert) // 独立校验
```

### 验证

`go test ./...` 覆盖五个枚举、nonce 复用拦截、公开观察不含秘密载荷、证书 JSON 往返与篡改拒绝、以及「两隐藏状态各自可解但无共同首步」的见证性质。
