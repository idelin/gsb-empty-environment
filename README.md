# GSB exact edit-distance pair search

零第三方依赖的 C++20 检索库，用于在字符串集合中精确找出所有真实
Levenshtein 距离不超过 `k` 的无序索引对，并返回精确距离。

## 特性

- 输入 `std::span<const std::string>` 与 `k`，输出按 `(first, second)`
  升序排列的 `Match{first, second, distance}`。
- 支持 `k = 1..4`，接口也接受 `k = 0..15`。
- 正确处理空串、重复串、单字符长重复、长度差边界、零近邻和高聚集簇。
- 无漏报：候选过滤全部是可证明的必要条件，最后由带 `k` 截断的
  Levenshtein 动态规划精确验证。
- 确定性结果；重复串按原始索引展开。
- 提供有序流式接口 `for_each`，超大结果集无需一次性放入内存。
- 无第三方依赖，CMake 目标可直接 `add_subdirectory`，并提供
  `gsb::edit_search` 别名。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

主要目标：

- 库：`gsb_edit_search`，别名 `gsb::edit_search`、`edit_search`
- CLI：`gsb_edit_search`
- 测试：`gsb_edit_search_tests`
- 基准：`gsb_edit_search_benchmark`

## C++ API

```cpp
#include <gsb/edit_search.hpp>

std::vector<std::string> strings = load_strings();
const std::uint32_t k = 4;

// 一次性返回全部结果，已按原始索引升序排序。
std::vector<gsb::Match> matches =
    gsb::find_similar_pairs(strings, k);

// 流式、同样有序，不会物化完整结果集。
gsb::EditDistanceSearch engine(strings, k);
engine.for_each([](std::uint32_t first,
                   std::uint32_t second,
                   std::uint32_t distance) {
    use(first, second, distance);
});

// 精确带截断距离；超过 cutoff 时返回 cutoff + 1。
std::uint32_t d = gsb::levenshtein_distance("ACGT", "AGGT", 4);
```

`EditDistanceSearch` 保存的是输入 span 的引用，构造该对象的字符串容器
必须在对象使用期间保持有效。便捷函数 `find_similar_pairs` 在调用期间
保证该条件。

若结果集可能达到数亿对，应使用 `for_each` 或 CLI；`find_all` /
`find_similar_pairs` 需要按结果对数量分配内存。

## CLI

```sh
gsb_edit_search --k 2 input.txt
gsb_edit_search 2 input.txt
cat input.txt | gsb_edit_search --k 2 --count
gsb_edit_search --k 2 --vector input.txt
```

输入为每行一个字符串；空行表示空串。输出为每行：

```text
first second distance
```

默认使用有序流式输出。`--count` 只输出结果数量，`--vector` 强制使用
一次性的 `find_all` 路径，`--time` 向 stderr 报告耗时。

## 精确过滤原理

对长度较短的一方 `A` 做以下过滤：

1. 长度差大于 `k` 直接排除。
2. 把 `A` 分成 `k + 1` 个非空连续块。若 `ED(A,B) <= k`，鸽巢原理保证
   至少一个块在 `B` 中完整出现。
3. 令 `q = floor(|A| / (k + 1))`。每个块至少含一个 `q`-gram；对任意
   `ED <= k`，被编辑破坏的 `A` 的 `q`-gram 位置至多 `k*q` 个，因此共享
   `q`-gram 数至少为 `|A| % (k + 1) + 1`。
4. 索引同时保存 q-gram 在字符串中的位置。真实编辑距离不超过 `k` 时，
   幸存 q-gram 在两串中的起始位置差不超过 `k`，据此进一步压缩候选。
5. 对长串和内存受限输入自适应采样 q-gram 起点；采样步长与缩短后的
   q-gram 长度联动，仍保证完整块中至少有一个被索引的 q-gram。
6. 候选先检查是否存在完整相同块，最后用带宽为 `k` 的精确 Levenshtein
   DP 计算真实距离。

重复字符串先按内容分组；完全相同的组内对距离为 0。组间候选只比较一次，
返回时再展开为所有原始索引对。

## 复杂度与内存

设 `n` 为字符串数、`L` 为平均长度。最坏情况仍受结果规模限制；典型低近邻
数据上，工作由候选 q-gram 命中和长度桶控制，而不是 `n^2` 次完整 DP。
索引按长度和 q-gram 块分批构建，块间内存会释放。

实现根据输入字节数和是否采用哈希/排序索引动态限制索引条目数，避免在
50 万条最大长度输入上无序增长。库不把输入复制到内部字符串容器。

本机 Release 单核实测（Apple Clang，`-O3`）：

| 数据 | 结果对数 | 耗时 | 峰值 RSS |
|---|---:|---:|---:|
| 500k，随机 32..256 字节，`k=4` | 0 | 约 57 s | 约 316 MiB |
| 500k，全部 256 字节随机串，`k=4` | 0 | 约 28 s | 约 398 MiB |
| 500k，100 字节高聚集簇，`k=4`，流式 | 4,165,585 | 约 42 s | 约 391 MiB |
| 3k，随机 32..256 字节，`k=4` 对比朴素全对 DP | 0 | 0.043 s 对比 12.68 s | 约 5 MiB |

3k 对比样例的单核加速约 294 倍；`k=1` 样例约 286 倍。不同硬件和输入
分布会有差异，可用 `gsb_edit_search_benchmark` 在本机复测。

## 测试覆盖

`tests/test_edit_search.cpp` 对每个 `k` 与朴素全对参照逐对比较：

- 空输入、两个空串、短串与空串；
- 交错重复组、长重复串、单字符长重复；
- 长度差为 `k` 和超过 `k`；
- 随机小串和 32..256 字节长串；
- DNA 高聚集簇；
- 直接距离函数随机差分测试；
- `find_all` 与有序 `for_each` 两条路径结果完全一致。
