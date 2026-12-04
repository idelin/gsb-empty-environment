# configcenter

仅依赖 Go 标准库的可嵌入配置中心引擎：分层配置合成（含显式墓碑）、
灰度规则求值与确定性分流、灰度转正/回滚事务，以及按最终合成视图
精确唤醒的长轮询通知中枢。

模块路径：`prescreen.local/ps-686c52b4ee/configcenter`

## 分层优先级

```
公共 Namespace (LayerPublic)
  └─ 集群默认   (LayerCluster，按 Instance.Cluster 选取)
       └─ 应用私有 (LayerApp)
            └─ 命中灰度分支 (CanaryBranch 增量，运行时动态叠加)
```

合并为纯函数式逐层覆盖：高层普通值覆盖低层同名键；高层
`Entry{Tombstone: true}` 删除（屏蔽）低层累积键。每次基础层写入都会
原子发布一个不可变 `Release`（ID 形如 `rel-3`），历史 Release 的三层
快照深拷贝保存，可随时回滚。

## 灰度匹配

- `Predicate` 支持标签 `ip` / `env` / `region` / `cluster` / `version`
  与自定义 `Labels`，操作符含 `eq/ne/in/notin/prefix/suffix/contains/semver`；
  同一规则内谓词按 AND 复合。
- `version` 使用自研语义版本范围解析：`>=1.0.0`、`<2.0.0`、`^1.2.3`、
  `~1.2.3`、`1.x`、逗号或空白分隔的 AND 组合，预发布按 SemVer precedence 比较。
- 百分比灰度严格按公式
  `FNV-1a-64(app + instanceID + salt) % 10000 < Weight`
  确定性分流，`Weight` 取值 0..10000；同一实例结果稳定。
- 多条规则按 `Priority` 升序（数值越小优先级越高）、同优先级按注册
  顺序，取第一条完全命中（谓词 AND 且百分比桶命中）且分支可用的规则。

## 有效版本令牌与长轮询

客户端通过 `Resolve` / `ResolveAll` 获得每个命名空间的 `View.ReleaseID`：

- 未命中灰度：主干 Release ID，如 `rel-3`；
- 命中灰度且分支在该命名空间有增量：`rel-3|canary-v2:2`
  （主干 ID + 分支 ID + 不可变修订号）。

长轮询 `Center.Poll(ctx, PollRequest{Instance, Vector, Timeout})` 携带
`namespace -> 有效 ReleaseID` 向量挂起。状态提交后，中枢对每个等待者
重算最终合成视图，仅当有效令牌变化或可重放的内容哈希变化时才发送唤醒
信号；响应包含最新 `Entries` 与相对旧向量的 `Delta`（upsert/delete）。
规则变更只唤醒匹配结果发生变化的实例，未命中灰度的普通实例不会被
灰度发布无效唤醒。

## 转正与回滚

- `PromoteBranch(id)`：在同一把写锁内把分支在所有命名空间的增量
  （值或墓碑）折叠进各自主干应用层，为每个受影响命名空间发布新的
  不可变 Release，提交后通知全部等待实例。
- `Rollback(ns, releaseID)`：把主干当前指针切到任意历史 Release，并
  恢复其冻结层快照；随后持有更新向量的客户端被精准唤醒并拿到历史视图。

## HTTP 嵌入

`Handler` 提供 `GET /healthz`、`GET /v1/config`（标签走 query）与
`POST /v1/longpoll`（JSON）。完整可运行示例见 `../cmd/configcenter`：

```bash
go run ./cmd/configcenter
curl 'http://127.0.0.1:8080/v1/config?namespace=application&env=gray&version=2.1.0'
```

## 测试

```bash
go test ./... -count=1
go test -race ./configcenter/
go test ./configcenter/ -bench=BenchmarkFanOutBroadcast20k -run='^$' -benchtime=3x
```

覆盖：多层墓碑逐级屏蔽与底层更新不覆盖高层、语义版本边界（含 caret/
tilde/通配/预发布）、FNV 公式对照与分布、规则优先级与百分比回落、
规则变更两轮精准唤醒隔离、灰度发布/分支修订隔离、过期向量即时差量、
转正原子性与 Release 不可变、任意历史版本回滚（含墓碑语义）一致性、
2 万实例扇出隔离规模测试、HTTP Handler 集成与 context 取消。
