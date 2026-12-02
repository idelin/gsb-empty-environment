多租户云原生集群准入控制面在创建与更新工作负载时，必须先按命名空间内多条 `LimitRange` 规则完成容器默认 `requests`/`limits` 补全与上下界/比例（`maxLimitRequestRatio`）校验，再在并发请求下对多条带 `scopeSelector` 的 `ResourceQuota` 执行原子配额核算，否则会出现并发超卖或 InitContainer 峰值估算失误。请为集群准入控制面实现可导入的 Go 资源默认注入与配额事务裁决包（仅用标准库）。包需精确实现 Kubernetes Pod 有效资源计算公式（普通容器之和与单个 InitContainer 最大值取较大者，再叠加 Pod 级 Overhead）、多条 `LimitRange` 规则的默认值注入顺序（显式 Limit 反向推导默认 Request）及 Min/Max/Ratio 校验；在配额层支持带 `Terminating`/`NotTerminating`/`BestEffort`/`NotBestEffort`/`PriorityClass` 作用域过滤的多条 `ResourceQuota` 并发原子预留、更新差值核算与删除释放，确保任意并发准入序列下已用配额绝不超限且绝不泄漏。通过 InitContainer 峰值边界、多作用域配额交叉与高并发 -race 压测验证零超卖与账本守恒。

## 包结构

模块 `prescreen.local/ps-ce14ee4f3d` 仅依赖 Go 标准库（核心为 `math/big`，保证 milli/binary 数量全程精确，无浮点误差）。

- `resource`：精确数量模型、`LimitRange` 默认注入与 Min/Max/`maxLimitRequestRatio` 校验、Pod 有效资源计算与 QoS 判定。
- `quota`：多作用域 `ResourceQuota` 匹配、单互斥量下的原子事务裁决（预留 / 差值更新 / 释放）与账本守恒检查。

## 关键语义

### 有效资源（`resource/effective`）

```
effective request = max(sum(普通容器 requests), max(单个 init 容器 request)) + pod overhead
effective limit   = max(sum(普通容器 limits),   max(单个 init 容器 limit))
```

Init 容器顺序执行，只有最大的单个峰值会与常驻容器足迹重叠；Overhead 仅叠加到 request。

### LimitRange 默认注入顺序

对每条 `LimitRange`（按切片顺序，后者只补缺）：

1. 先应用 `defaultRequest` 填充缺失 request；
2. 再应用 `default`：两者皆缺则都取默认值；只有显式 limit 而无 request 时，由该 limit 反推 request；只有显式 request 时保留 request 并补默认 limit；
3. 全部 range 处理后再做一次 limit → request 兜底反推；
4. 最后对每个容器执行 Min/Max 边界与 `maxLimitRequestRatio`（精确分数交叉比较）校验，并对 Pod 型条目做聚合边界校验。

### 配额事务（`quota.Manager`）

- 作用域：`Terminating`/`NotTerminating`/`BestEffort`/`NotBestEffort` 与带 `In`/`NotIn`/`Exists`/`DoesNotExist` 操作符的 `PriorityClass` 选择器；legacy `scopes` 与 `scopeSelector` 取合取。
- `Admit`：单临界区内完成「匹配 → 逐配额硬限校验 → 提交」，任一配额超限则全部不记账（all-or-nothing），并发下线性化（linearizable）、无超卖。
- `Update`：重算足迹并按差值记账，作用域迁移（如变为 Terminating）原子地把电荷从旧配额搬到新配额；被拒绝时账本完全回滚。
- `Release`：精确删除该 Pod 在所有匹配配额上的预留；重复释放与未知 UID 均报错，杜绝泄漏。
- `LedgerConsistent`：重算每个 Pod 的逐配额电荷并与运行总额逐项比对，压测后用于验证账本守恒。

## 运行验证

```bash
go test ./...
go test -race -count=1 ./...
```

测试覆盖：数量解析/精确运算、四条默认注入路径、Min/Max/Ratio 违规、Init 峰值与 Overhead 边界、五类作用域矩阵、多配额交叉的全有/全无、作用域迁移差值、以及 64 goroutine × 200 次准入的 `-race` 高并发零超卖与全释放归零。
