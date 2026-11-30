Ceph 分布式存储无需中心查表即可让所有客户端与 OSD 独立算出任意 Placement Group（PG）的副本归属列表，核心在于 **CRUSH `straw2` 算法** 与规则虚拟机（`take` / `choose` / `chooseleaf` / `emit`）：1）**`straw2` 精确抽签与最小数据迁移**：桶内每个子项 `i` 具有 16.16 定点权重 `w_i`，抽签值按 `ln(hash(x, i, r) / 2^32) / w_i` 计算（在标准实现中用 `crush_hash32_3` 与查表/高精度对数保证跨平台确定性，权重为 0 的子项直接跳过永不选中！），选出最大抽签值的子项，从而在任意 OSD 权重变更或增删时仅迁移理论最优比例的 PG！2）**`firstn`（副本）vs `indep`（纠删码）重试语义**：当某次选出的节点与已选集合重复（Collision）或处于 `out`（`weight == 0`）或某子树下无可用叶子时，必须递增重试计数 `r` 重新抽签（区分局部重试 `choose_local_tries` 与 `choose_total_tries` 上限）；在 `firstn` 模式下，遇冲突后剩余槽位前移紧凑填满；而在 `indep` 纠删码模式下，每个槽位固定对应其分片索引 `rep`，单槽位失败只能标记为 `CRUSH_ITEM_NONE (-1)` 绝不可导致其他分片整体移位！3）**`chooseleaf` 故障域隔离**：要求最终选出的 `N` 个 OSD 必须严格分布在不同故障域（如不同 `Rack` 或不同 `Host`）内，且若在某选定 `Host` 下找不到可用 OSD，须回溯到 `Rack`/`Root` 级别重选另一个未占用的 `Host`！为分布式存储控制面交付可导入的零外部依赖 Go CRUSH `straw2` 拓扑编译与放置映射包。规则：1）支持完整层级拓扑（`root -> rack -> host -> osd`），维护每项权重、`out` 标记及自动向上汇总桶权重；2）实现确定性 `straw2` 抽签（严格处理 0 权重项跳过与全 0 子树返回失败）、`firstn` 与 `indep` 两种 `choose`/`chooseleaf` 规则步进；3）支持设备权重调整与 OSD 标记 `out` 后，验证故障域 100% 零冲突、跨集群数万 PG 统计分布与权重比例误差在合理范围内，且单节点下线时非受影响 PG 保持最小迁移率（`indep` 模式仅对应分片变化，其余分片位置严格不动！）。验收覆盖 `straw2` 权重比例收敛与单 OSD 下线最小迁移、`firstn` 紧凑填充 vs `indep` 固定槽位 `-1` 占位差异、`chooseleaf` 跨故障域隔离回溯重选及 0 权重项严格排除。

## Go 包

实现位于 `crush/`，包导入路径：

```go
import "prescreen.local/ps-8dc4bfad15/crush"
```

仅使用 Go 标准库。核心特性：

- 完整 `root -> rack -> host -> osd` 层级；叶子权重为 16.16 定点，桶权重自动向上汇总。
- Ceph 风格 `crush_hash32_2/3` 与纯整数 Q32.32 对数，所有抽签结果跨平台一致。
- `firstn` / `indep` 两种 `choose`、`chooseleaf`；支持显式 `take` / `choose` / `chooseleaf` / `emit` 规则链。
- `SetWeight`、`SetOut`、`Remove` 修改拓扑后立即更新所有祖先有效权重。

```go
package main

import (
	"fmt"

	"prescreen.local/ps-8dc4bfad15/crush"
)

func main() {
	c := crush.NewCluster()
	_, _ = c.AddRoot(1, "root")
	_, _ = c.AddRack(1, 10, "rack-a")
	_, _ = c.AddHost(10, 100, "host-a")
	_, _ = c.AddOSD(100, 1000, "osd.0", 1.0)
	_, _ = c.AddOSD(100, 1001, "osd.1", 2.0)

	// 便捷入口：默认 Host 故障域，3 副本。
	replicas, err := c.PlaceFirstN(42, 3)
	fmt.Println(replicas, err)

	// 显式规则与 EC 固定槽位语义。
	rule := crush.ErasureRule(1, 4, crush.TypeHost)
	shards, err := c.PlaceRule(42, 0, rule)
	fmt.Println(shards, err) // 失败槽位保留为 crush.ItemNone (-1)
}
```

## 语义说明

- `firstn`：成功项紧凑追加。候选不足时返回已选前缀并包装 `ErrInsufficient`。
- `indep`：返回长度始终等于分片数，失败槽位为 `ItemNone`。规范槽位由最后一次非零声明权重决定（`out` 或 `SetWeight(id, 0)` 都不改变其他槽位的规范选择）；失效槽位只在本域或未占用域中修复，替换不会占用其他槽位的故障域，因此其余槽位严格不动。
- `chooseleaf`：按设备权重做 straw2，并强制最终叶子在指定故障域内唯一；已占用故障域或无可用叶子的子树会被排除并在剩余候选上回溯重选。
- 权重为 0、`out` 项和全 0 子树在抽签前即被排除，不会因哈希值碰巧占优而被选中。

## 验证

```sh
go test ./...
go test -race ./...
```

测试覆盖权重比例收敛、`firstn`/`indep` 差异、故障域隔离与回溯、零权重排除、单 OSD 下线迁移稳定性，以及不同拓扑插入顺序下的确定性。
