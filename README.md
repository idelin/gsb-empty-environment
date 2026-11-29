# jemalloc-lite

一个可嵌入的 C++17 分配器实现，覆盖 jemalloc 风格的分层结构：

- 指数/线性 Size Class：`8 B .. 14 KiB` 小对象，`> 14 KiB` 走整页 Large Extent。
- 多 Arena，每个 Size Class 一个独立 Bin 锁。
- 每线程 `tcache`，按批 Fill/Flush；线程退出自动刷回。
- Slab 使用 packed 2-bit 位图追踪 `Free / Allocated / Cached`，低地址未满 Slab 优先。
- Slab 全空后立即从 Bin 摘除，整段归还 Extent Manager 并与同状态邻接空闲段合并。
- `Dirty -> Muzzy -> Retained` 虚拟时钟衰减，支持线性与 smoothstep（sigmoidal）预算。
- 页级复用顺序：`Dirty`、`Muzzy`、`Retained`，最后才扩展虚拟地址区间。
- 跨线程释放、对齐分配、`realloc`、`calloc`、Double-Free/非法指针检测。

零第三方依赖，只使用 POSIX `mmap` / `madvise`。实现面向 Linux 等提供匿名映射的系统。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库和测试均以以下选项编译，并要求零告警：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

Sanitizer 构建：

```sh
cmake -S . -B build-asan -DJEMALLOC_ENABLE_SANITIZERS=ON
cmake --build build-asan -j
ASAN_OPTIONS=detect_leaks=0 ./build-asan/jemalloc_tests
```

## 快速使用

```cpp
#include <jemalloc/allocator.hpp>

jemalloc::Config config;
config.arena_count = 4;
config.tcache_max = 64;
config.dirty_decay_ms = 1000;
config.muzzy_decay_ms = 1000;

jemalloc::Allocator allocator(config);

void* p = allocator.allocate(200);
// ... use p ...
bool ok = allocator.deallocate(p);  // false: invalid or double free

allocator.flush_thread_cache();
allocator.advance_time(1000);       // Dirty -> Muzzy
allocator.advance_time(1000);       // Muzzy -> Retained (MADV_DONTNEED)

jemalloc::Stats stats = allocator.stats();
```

`Allocator` 实例是线程安全的。线程首次使用某个实例时会获得该线程自己的
`tcache`，并按 round-robin 绑定到一个 Arena。线程退出时 `tcache` 析构并全量刷回。
不同线程可以释放彼此分配的对象。

## 主要接口

| 接口 | 说明 |
| --- | --- |
| `allocate(bytes)` | 抛出 `std::bad_alloc`/`std::invalid_argument`；默认 16 字节对齐 |
| `allocate(bytes, alignment)` | 任意 2 的幂对齐，较大对齐使用专门 Extent |
| `calloc` / `reallocate` | 标准 C 语义；`reallocate` 保留内容 |
| `deallocate(pointer)` | 成功返回 `true`；Double-Free/非法指针返回 `false` |
| `usable_size` / `owns` | 查询可用字节数/地址归属 |
| `flush_thread_cache()` | 当前线程缓存全量 Flush，空 Slab 立即摘除 |
| `advance_time(ms)` | 推进虚拟时钟并处理所有到期衰减工作 |
| `decay(page_limit)` | 不推进时钟；`0` 使用 `Config::decay_batch_pages` |
| `stats()` | 汇总字节、页数、Slab、填充/刷回、错误计数 |
| `arena_stats()` | 每个 Arena 的页状态和 Slab 数 |
| `size_class_for` 等 | 公共 Size Class 查询函数 |

## 关键语义

### Size Class 与碎片

Size Class 序列为：

```text
8, 16, 32, 48, 64, ..., 4096, 5120, 6144, 7168,
8192, 10240, 12288, 14336
```

`internal_fragmentation_ratio(request)` 可查询内部碎片率。对 `128 B` 以上请求，
相邻类按最多 1.25 倍增长，内部碎片不超过 25%；极小对象的类间隔受 16 字节自然对齐
约束。所有普通返回地址至少 16 字节对齐，`usable_size >= request`。

### Slab 与 Bin

每个 Slab 位于页边界，大小取决于 Size Class（最多 16 页）。Bin 以 Slab 基地址排序，
Fill 总是选择地址最低且仍有空闲槽位的 Slab。2-bit 位图状态：

- `Free`：可被 Bin 填充。
- `Allocated`：返回给用户。
- `Cached`：被某个 `tcache` 持有，Bin 不得再次分配。

`Cached` 状态既保证缓存期间不会出现双分配，也使即时 Double-Free 能在原子状态转换处
被拦截。Flush 将 `Cached -> Free`；当全部槽位为 `Free` 时，Bin 在持锁状态下将 Slab
摘除，并交给 Arena 的 Extent Manager。

### Extent、回收与统计

每个 Arena 惰性映射虚拟地址区间。空闲页段按状态排队：

1. `Dirty`：仍有驻留页，可无缺页复用。
2. `Muzzy`：标记为可回收；支持 `MADV_FREE` 时使用该建议。
3. `Retained`：`MADV_DONTNEED` 后保留地址映射，后续可重新提交。

分配页段时严格按 `Dirty -> Muzzy -> Retained` 查找 best-fit；没有合适页段时才扩展。
同状态相邻页段合并；不同衰减状态之间保留边界，避免刚完成的衰减被一次合并撤销。

`Stats` 字段：

- `allocated`：用户当前请求的逻辑字节总数（大小对象均按请求大小累计）。
- `active`：已交给 Slab/Large 的页字节数。
- `dirty` / `muzzy` / `retained`：各衰减状态页字节数。
- `resident`：`active + dirty + muzzy`；`Retained` 已物理回收。
- `resident`、`dirty` 等在衰减完成后按预期归零。

`advance_time` 在到期前按线性或 smoothstep 比例逐页迁移，到期时清空对应队列。
显式 `decay(page_limit)` 可用于限制单次迁移页数。

## 测试覆盖

`tests/test_allocator.cpp` 包含：

- Size Class 边界、单调性、碎片率和大对象边界。
- 多尺寸分配、内容校验、对齐分配、`calloc`、`realloc`。
- 低地址 Slab 优先复用与全空 Slab 自动摘除。
- 即时 Double-Free、释放后再 Double-Free、非法栈指针拦截。
- 跨线程释放、线程退出自动 Flush、零逻辑泄漏。
- 4 生产者 + 4 消费者并发压测：跨线程释放、内容 canary、Double-Free 计数。
- `Dirty -> Muzzy -> Retained` 的中间态和最终 `dirty == 0`。

测试已通过 AddressSanitizer/UBSan 与 ThreadSanitizer 构建。
