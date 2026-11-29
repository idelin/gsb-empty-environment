FoundationDB 通过无状态的 Proxy 收集事务批并交由内存态 Transaction Resolver 串行判定乐观并发冲突，实现严格可串行化（Strict Serializability）：每笔待提交事务携带 `read_version`、若干左闭右开字节区间 `ReadConflictRanges [begin, end)` 与 `WriteConflictRanges [begin, end)`；Resolver 维护过去 5 秒窗口（例如 `window = 5_000_000` 个版本）内所有已提交写区间到其 `commit_version` 的区间映射。判定事务 `T` 时：1）若 `T.read_version < min_readable_version`（因窗口推进淘汰，已无法判断其间是否发生过写冲突），必须立即返回 `TOO_OLD` 中止；2）只有当 `T` 的所有 `ReadConflictRanges` 中均**不存在**任何 `commit_version > T.read_version` 的已提交写区间时，`T` 才获准提交，并将其 `WriteConflictRanges` 以当前 `commit_version` 写入历史映射——关键在于**同一批次内后序事务必须能看到同批前序已通过事务的写区间**（Batch-Internal Write-Read Conflict），即使它们共享或相邻版本，绝不可让两个互相冲突的同批事务同时通过；3）支持只读事务（`WriteConflictRanges` 为空时免写入历史映射但仍须遵守 `read_version` 有效性检查）以及多 Resolver 按键空间静态分片时的两阶段全票通过合并（任一分片判冲突则整笔事务作废，且其他分片绝不可提前污染全局历史映射！）。为分布式事务系统交付可导入的零外部依赖 Go FoundationDB 风格区间冲突解析与多片协调包。规则：1）实现高效的字节序区间历史结构（支持任意长度 `[]byte` 键、区间合并/分裂、按 `commit_version` 精确查询 `[begin, end)` 内最大写入版本，以及随 `commit_version` 推进按窗口清理过期历史并推进 `min_readable_version`）；2）实现单分片批量事务解析（精确处理同批前后冲突、空读集/空写集、边界开闭区间 `[a, b)` 与 `[b, c)` 不相交不误判）；3）实现多分片 Resolver 协调协议：先在所有涉及分片上做无副作用探测或预留，仅当所有涉及分片均无冲突时才原子提交各分片写区间，避免部分提交污染后续事务；4）提供高强度随机对比测试（与暴力线性扫描模型逐批比对）、同批写后读冲突、边界不相交及多分片部分冲突防污染测试。

## fdbresolver 包

`fdbresolver/` 是一个零外部依赖（仅用 Go 标准库）的 FoundationDB 风格乐观并发冲突解析与多片协调包，可直接 `import "prescreen.local/ps-7d02a152a7/fdbresolver"`。

### 分层结构

- `IntervalHistory`（`history.go`）：基于随机 Treap 的字节序分区区间映射。每个节点是一个分区边界 `[key, next-key)`，`value` 为该分区的最大写入版本，`subMax` 缓存子树最大值。
  - `AddRange(begin, end, commitVersion)`：区间 max 更新，重叠写保留最高版本。
  - `MaxVersion(begin, end)`：精确查询半开区间内的最大写入版本，O(log n)。
  - `Purge(retainVersion)`：按版本窗口过期历史；保留全部边界节点（含归零分区），避免后续细粒度写需要的边界被合并删除。
  - 新插入边界从前驱分区继承版本，因此仅插入查询边界不会改变区间到版本的语义映射；键做防御性拷贝。
- `Resolver`（`resolver.go`）：单分片有序批解析。
  - 严格按规格：仅当某读区间存在 `commit_version > read_version` 的已提交写时判 `CONFLICT`；`read_version < min_readable_version` 判 `TOO_OLD`。
  - 同批后序事务通过每批独立的 scratch 历史看到前序已通过事务的写区间（Batch-Internal Write-Read），互不冲突的相邻半开区间 `[a,b)` 与 `[b,c)` 不会误判。
  - 只读事务（写集为空）不写历史但仍做读版本有效性检查。
  - `ResolveBatch` 自动分配提交版本，`ResolveBatchAt` 支持共享/相邻版本。
- `Coordinator`（`coordinator.go`）：多 Resolver 静态分片的两阶段协调。
  - 阶段一：在每个涉及分片上对全局历史 + 每分片 scratch 做无副作用探测/预留，全局历史此时完全不变。
  - 全票合并：任一分片对任一事务判冲突/过旧，则该事务在所有分片作废。
  - 阶段二：仅当全部通过，才把已接受写区间原子安装进各分片全局历史，随后所有分片锁步推进版本与窗口，杜绝部分提交污染。
  - `ShardRouter` 按区间 `begin` 分片；`PrefixRouter` 提供 `IsLocal` 校验，跨分片区间需调用方在边界处预先切分。

### 判定语义

- 决策类型：`COMMIT` / `CONFLICT` / `TOO_OLD`。
- 版本窗口默认 `DefaultWindow = 5_000_000`，`min_readable_version = max(0, commit_version - window + 1)`。
- 区间均为左闭右开 `[begin, end)`，任意长度 `[]byte` 按原始字节序比较。

### 测试

`*_test.go` 包含高强度随机对比测试（与暴力线性扫描模型逐批、逐区间、逐分片比对，含窗口过期）、同批写后读冲突链、半开边界不相交、空读/空写集、`TOO_OLD`、共享提交版本，以及多分片部分冲突防污染（直接检查未通过分片的历史未被写入）。运行：

```
go test ./... -count=1
go test -race ./...
```
