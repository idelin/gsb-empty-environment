# PagedAttention KV-Cache 与前缀缓存管理库

零外部依赖的 C++17 可嵌入库，实现固定 block size 的 PagedAttention 物理块池、
Automatic Prefix Caching、Beam Search / Parallel Sampling 的 Copy-on-Write 分叉、
LRU 前缀块驱逐、优先级整序列抢占，以及 Swap-Out / Swap-In / Recomputation 恢复。

编译选项固定为 `-std=c++17 -Wall -Wextra -Wconversion -Werror`。

## 目录

- `include/paged_kv/paged_kv_cache.hpp`：公共 API、配置、快照与审计报告。
- `src/paged_kv_cache.cpp`：块池、引用计数、哈希索引、CoW、抢占和审计实现。
- `tests/test_paged_kv.cpp`：确定性单元测试。
- `tests/stress_paged_kv.cpp`：随机多序列、Beam 分叉、抢占和换回压测。
- `tests/thread_stress_paged_kv.cpp`：4 线程并发 Beam 家族与中止压测。
- `CMakeLists.txt`：静态库、单元测试和压测目标。

## 构建与验证

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure

./build/paged_kv_tests
./build/paged_kv_stress --seed 20261202 --iterations 5000
```

压测支持 `--seed <uint64>` 和 `--iterations <int>`。默认 CTest 使用
`--seed 20261202 --iterations 5000`。压测在每次关键操作后调用 `audit()`，
检查物理引用计数、逻辑表引用总和、块状态分区和块内 token 内容。

## 快速使用

```cpp
#include "paged_kv/paged_kv_cache.hpp"

int main() {
    paged_kv::Config config;
    config.block_size = 16;
    config.num_blocks = 1024;
    config.preemption_strategy = paged_kv::PreemptionStrategy::SwapOut;

    paged_kv::PagedKVCache cache(config);

    const std::vector<paged_kv::Token> prompt = {1, 2, 3, 4};
    cache.create_sequence(1, prompt, /*priority=*/0);
    cache.append_token(1, 5);

    // Beam Search / Parallel Sampling：先共享全部逻辑块，写尾部时再 CoW。
    cache.fork_sequence(1, 2, /*priority=*/1);
    cache.append_token(2, 6);

    // 压力不足时可显式抢占；自动分配也会按优先级触发同样路径。
    cache.preempt_sequence(1);
    cache.swap_in_sequence(1);

    const paged_kv::AccountingReport report = cache.audit();
    return report.balanced ? 0 : 1;
}
```

## 会计与缓存语义

- 每个物理块维护 `ref_count`。每个运行中序列逻辑块表中的一个映射计一次引用；
  `audit()` 会遍历所有运行序列重新计算期望引用数并逐块比较。
- 物理块分为三类，且严格满足：
  `free_blocks + active_blocks + cached_blocks == num_blocks`。
  - `Free`：位于空闲栈，引用数为 0。
  - `Active`：至少被一个活跃序列逻辑块表引用。
  - `Cached`：引用数为 0，但仍是内容哈希前缀缓存，位于 LRU 链表。
- 完整块哈希按链式关系计算：
  `H[0] = hash(0, tokens_of_block_0)`，
  `H[i] = hash(H[i-1], tokens_of_block_i)`。
  未填满的尾部块不计算内容哈希，也不进入前缀索引。
- 完整块完成时先按哈希、父哈希和完整 token 序列精确查找；命中则把当前逻辑槽
  切换到已有物理块，并回收本次新分配的临时块。相同前缀可被多个序列或分叉共享。
- 分配顺序为：空闲块栈 → LRU 中引用数为 0 的前缀缓存块 → 按调度优先级选择
  牺牲序列执行整序列抢占。`priority` 数值越大表示越重要、越晚被牺牲；同优先级
  按创建时间和序列 ID 确定性选择。
- `SwapOut` 将每个逻辑块的 token 载荷复制到主机侧模拟块表；`Recompute` 保存
  完整 token 历史，换回时重新追加并再次利用前缀缓存。换入失败会回滚本次已建立
  的引用，主机表保留以便重试。
- `abort_sequence()` 移除序列逻辑表并释放引用；仍被其他序列引用的块继续保持
  Active，最后一个引用释放且为完整哈希块时转入 Cached/LRU，部分尾部块直接回到
  Free。
- 所有公共方法由同一把 `std::mutex` 序列化，可由嵌入引擎的调度线程或多线程
  工作线程直接调用；返回的快照均为值拷贝。

## 已验证场景

- 基本动态追加、跨块分配、完整块哈希和尾部块不入索引。
- 相同完整前缀的多序列物理块共享与前缀命中计数。
- 父序列与多个 Beam 子序列在同一共享尾部上的三路 CoW 隔离和内容正确性。
- LRU 驱逐、缓存块回收、优先级低的序列先被抢占。
- Swap-Out、缓存仍命中、缓存已驱逐后重新分配、Swap-In 以及压力下换入触发
  其他序列抢占的乒乓路径。
- Recomputation 抢占与重建。
- 共享块中止、挂起序列中止、未知 ID、重复 ID、非法配置和超长序列容量失败回滚。
- 30 个随机种子各 1000 次操作，以及 `--seed 20261202 --iterations 5000`
  随机并发/Beam 压测；默认 workload 中前缀命中率约 84.5%，并持续触发缓存驱逐、
  抢占、换入和 CoW，最终审计始终平衡。
- 4 个真实线程并发创建、分叉、追加和中止 320 个 Beam 家族，公共 API 互斥
  序列化后无操作失败，结束时会计审计平衡。
- 使用 `-fsanitize=address,undefined` 构建运行单元测试和随机压测，未报告
  AddressSanitizer 或 UndefinedBehaviorSanitizer 问题。
