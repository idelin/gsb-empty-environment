# Radix KV Cache

面向在线大模型推理的零依赖、header-only C++17 KV 块管理与压缩前缀
Radix Tree。实现位于 `include/radix_kv_cache.hpp`，兼容包含名
`kv_radix_cache.hpp` 与 `kv_cache.hpp`。

## 构建

```bash
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

测试目标使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror`
编译。库本身是 `INTERFACE` target：

```cmake
target_link_libraries(app PRIVATE radix_kv_cache::radix_kv_cache)
```

## 核心模型

- 物理显存被划分为 `total_blocks` 个定长块，每块保存
  `block_size` 个 token。
- 每条树边包含一个或多个完整块，因此边标签长度始终是
  `block_size` 的整数倍。根节点没有边和物理块。
- 每个节点记录 `edge`、`blocks`、活跃路径钉住计数 `ref_count`
  和 `last_access_tick`。把一条请求钉在节点上会递增根到该节点的
  所有 `ref_count`。
- 未满尾块不属于 Radix Tree，其物理块状态为
  `UNCACHED_ACTIVE`。块填满后才作为完整块节点进入缓存树。
- 块池分类满足：

  ```text
  free_blocks + tree_owned_blocks + uncached_active_blocks == total_blocks
  ```

## API

```cpp
#include "radix_kv_cache.hpp"

kvradix::RadixKVCache cache(/*total_blocks=*/1024, /*block_size=*/16);

kvradix::MatchResult match =
    cache.match_and_pin({1, 2, 3, 4, 5, 6, 7, 8});
// match.matched_tokens 是整块对齐的最长公共前缀长度。
// match_and_pin 取得的独立 pin 必须通过 cache.unpin(match.node) 释放。

kvradix::Status status = kvradix::Status::OK;
kvradix::SequenceId request = cache.create_sequence({101, 102, 103}, &status);

std::vector<kvradix::CopyOp> copy_ops;
status = cache.append(request, {104, 105}, &copy_ops);

kvradix::SequenceId branch = kvradix::kInvalidSequence;
status = cache.fork_sequence(request, branch);
```

### 前缀匹配与中途分裂

`match_and_pin(tokens)` 只匹配完整块。当公共前缀终止于一条边的
中间块边界时，边会原地分裂为：

```text
parent -- common blocks --> new middle -- remaining blocks --> old child
```

新中间节点继承旧子节点的活跃 `ref_count` 和前半段物理块归属；
旧子节点保留后半段块。随后新请求的根路径 pin 再递增中间节点计数。

### 请求追加与 COW

`fork_sequence` 让父子序列共享当前全部块（包括未满共享尾块），
并递增每个块的引用计数。向共享的未满尾块追加 token 时，
`append` 自动分配新块并返回：

```cpp
kvradix::CopyOp{src_block, dst_block, valid_tokens}
```

内核可据此复制 `valid_tokens` 个有效 token 后再写入新 token。
源块保持不变，因此不会污染其他分叉。若追加内容恰好与其他序列
已经缓存的完整块相同，实现会采用该缓存块并回收临时块。

### LRU 驱逐与 OOM

`evict(needed_blocks)` 只考虑满足 `ref_count == 0` 的叶节点，
按 `last_access_tick` 从旧到新回收。删除叶节点后：

- 若父节点变成新的无引用叶节点，它会立即进入可驱逐集合；
- 若无引用内部节点仅剩一个子节点，会合并边和块列表以避免树退化。

OOM 检查在执行任何回收前完成。如果
`free_blocks + reclaimable_blocks < needed_blocks`，返回
`Status::OOM_PREEMPT_REQUIRED`，块池和树结构保持不变。

## 内省与校验

- `stats()` / `conservation_holds()`：块分类和守恒。
- `node_view()` / `block_info()` / `sequence_info()`：调试与调度集成。
- `reclaimable_blocks()` / `available_blocks()`：驱逐预检。
- `compact_inactive()`：主动压缩无引用单子节点。
- `check_invariants(&error)`：完整校验树、pin 路径、块引用计数、
  边对齐和可驱逐集合。
