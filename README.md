数据库与元数据服务缓冲池在面对批处理顺序扫描与高频局部连续访问（同一页面在 1 毫秒内被同一事务连续读 5 次，实则只算一次热点访问）时，普通 LRU 与简单 LFU 均会产生严重误判。O'Neil 等人提出的经典 LRU-K 算法通过追踪每页最近 K 次（如 K=2 或 K=3）**非相关**访问时间戳 `HIST(p)` 以及最后一次访问时间 `LAST(p)`，按倒数第 K 次访问距离（Backward K-Distance）实施淘汰，并引入相关参考周期（Correlated Reference Period, CRP）消除短时突发重复访问污染。请用 C++17 实现可嵌入存储/缓存中间件的通用 LRU-K 引擎库（零外部依赖，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警）。核心实现须严格遵循 O'Neil 论文规范：1）每个页面维护长度为 K 的历史时间戳环 `HIST(p)[0..K-1]` 与 `LAST(p)`，并保留独立的历史信息留存周期（Retained Information Period, `RIP`）：已从物理缓存驱逐的页在一定时间内仍保留其 `HIST(p)` 元数据（有界历史表上限防无限增长），以便再次访问时能准确识别二次热点；2）CRP 相关参考周期合并：当缓存命中某页 `p` 时，若 `now - LAST(p) <= CRP`，则判定为同一次相关突发访问，**仅更新 `LAST(p)` 而绝不向前推进 `HIST(p)`**；仅当 `now - LAST(p) > CRP` 时，将相关段长度 `correl_period = LAST(p) - HIST(p)[0]` 平移累加并把 `now` 压入 `HIST(p)[0]`；3）淘汰决策与 Pin 保护：淘汰时跳过所有被 `Pin` 固定及正处于 `now - LAST(p) <= CRP` 保护期内的页，在其余驻留页中选取倒数第 K 次访问时间 `HIST(p)[K-1]` 最小（若访问不足 K 次则 `HIST(p)[K-1] == 0`，优先淘汰；多页同为 `0` 时按 `HIST(p)[0]` 最老的 FIFO/LRU 决胜）的页驱逐；4）支持任意 `K >= 1` 配置、变长字节权重容量与无损历史淘汰清理。测试须对比参考模型验证 CRP 突发访问抑制、不足 K 次页的二级决胜、驱逐后在 `RIP` 内重访晋升以及扫描抗污染能力。

---

# 实现与验证

本仓库交付一个零外部依赖的 C++17 通用 LRU-K 引擎（header-only）、一套与规范逐条对照的测试/参考模型，以及 CMake/CTest 构建。

## 目录

- `include/lru_k/lru_k.hpp`：引擎 `lru_k::LruKCache<Key, Value, Hash, KeyEqual>` 与 `Config` / `Stats` / `LookupState`。
- `tests/test_lru_k.cpp`：零依赖检查框架、逐字参考模型 `SpecReference`、无 CRP 朴素 LRU-K 对照 `NaiveLruK`、10 组确定性场景/生命周期测试与 1 组种子化随机差分模糊。
- `examples/basic_usage.cpp`：3 帧 × 4 KiB 缓冲池用法演示（突发合并、扫描驱逐、RIP 晋升、回写回调）。
- `CMakeLists.txt`：`lru_k` INTERFACE 库、`lru_k_tests`、`lru_k_example` 与 CTest。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

或直接使用题目规定的标志编译测试：

```bash
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  tests/test_lru_k.cpp -o lru_k_tests && ./lru_k_tests
```

加大差分模糊强度（默认 120 种子 × 250 步）：

```bash
LRUK_FUZZ_SEEDS=800 LRUK_FUZZ_STEPS=500 ./build/lru_k_tests
```

Sanitizer 验证：

```bash
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
  -fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g \
  -Iinclude tests/test_lru_k.cpp -o lru_k_tests_asan
ASAN_OPTIONS=detect_leaks=0 ./lru_k_tests_asan
```

当前环境（g++ 15.2）下，测试与示例在题目四项标志外加 `-Wshadow -Wpedantic -Wsign-conversion` 仍零告警；默认套件 262 项检查全部通过，800×500 差分模糊在 ASan/UBSan 下无差异、无内存/未定义行为报告。

## 语义映射（对照 O'Neil 论文与任务条款）

- 显式逻辑时钟：所有操作接收调用方提供的 `lru_k::Time now`（毫秒，建议单调递增），策略完全确定性，便于测试与嵌入；库本身不读取墙钟。
- 每键控制块 `Record`：长度运行期可配的 `hist`（K 位移位环，`hist[0]` 为最新**非相关**引用，`hist[K-1]` 为倒数第 K 次；未用槽恒为 `0`）、`last`（含相关引用的 `LAST(p)`）、`independent`（已记录独立引用数）、`pin_count`、字节权重、驻留标志、RIP 截止时间与单调 `id`。
- CRP 合并（`touch` 驻留命中 / `put` 命中驻留）：`now - LAST(p) <= crp_ms` 时只执行 `LAST(p) = now`，`HIST` 冻结（边界 `== CRP` 同样合并，符合论文 Time-Out Correlation）。
- 非相关推进：先算 `correl_period = LAST(p) - HIST(p)[0]`（刚闭合的相关段长度），再按论文 Figure 2.1 的平移累加做降序环移 `HIST[i] = HIST[i-1] + correl_period`（降序就地移动保证读取的是平移前值；仅移动 `independent` 个有效槽，因此不足 K 次时 `HIST[K-1]` 严格为 `0`），最后 `HIST[0] = now; LAST = now`。K=1 时环移为空，退化为 CRP 感知 LRU。
- 淘汰选择：线性扫描全部驻留页，跳过 `pin_count > 0` 的页与 `now - LAST(p) <= CRP` 保护期内的页（论文资格条件 `t - LAST(q) > CRP`）；候选按 `(HIST[K-1], HIST[0], id)` 字典序取最小——即 `HIST[K-1]` 最小者驱逐；`HIST[K-1] == 0`（不足 K 次）最优先；同 `0` 按最老 `HIST[0]`（最小时间戳）FIFO/LRU 决胜；仍相同用创建 `id` 做确定性最终决胜。
- 变长字节容量：`Config::capacity_bytes` 为字节预算，每条目以 `put(..., weight)` 声明字节权重；每次写入后循环淘汰直到 `used_bytes <= capacity`，故一次插入可驱逐多个页；`weight > capacity_bytes` 直接拒绝且无状态变更。
- RIP 与有界历史表：`rip_ms > 0` 时，驱逐仅把记录转为 `Retained` 并设置 `retain_until = evicted_at + rip`，负载经驱逐回调移出；`purge_expired(now)` 作为论文中的异步 demon 清理超期块（`now > deadline`，边界保留）。`max_retained_history` 限定保留元数据条数，超限先按最老 `(evicted_at, id)` 丢弃。两类清理都只作用于非驻留记录，驻留页 `HIST` 绝不丢失（无损清理）。
- RIP 内重访晋升：对 `Retained` 键调用 `put` 载入新值即晋升，原 `HIST/LAST/independent` 原样携带，晋升引用再走同一 CRP 状态机，因此二次热点能依据旧 K 距离参与淘汰；超过 RIP 未清理时按新控制块初始化。
- Pin 保护：`pin(key)/unpin(key)` 为计数式固定，仅驻留页可 pin；被 pin 页不参与淘汰。
- 驱逐回调：`set_eviction_callback` 签名 `void(const Key&, Value&&, Weight, Time)`，可用于脏页回写、帧释放或审计；回调期间不应重入缓存。

## API 速览

```cpp
#include "lru_k/lru_k.hpp"

lru_k::Config cfg;
cfg.k = 2;                 // 任意 K >= 1
cfg.crp_ms = 10;           // 相关参考周期（毫秒）
cfg.rip_ms = 200;          // 驱逐后历史留存周期（毫秒）
cfg.capacity_bytes = 3 * 4096;  // 字节容量
cfg.max_retained_history = 4096; // 有界保留历史表

lru_k::LruKCache<int, Page> cache(cfg);
cache.set_eviction_callback([](const int& key, Page&& page,
                               lru_k::Weight bytes, lru_k::Time now) {
    /* write-back / release */
});

cache.put(page_id, std::move(page), /*weight=*/4096, /*now=*/1000);
Page* p = cache.touch(page_id, now);   // 驻留命中，应用 CRP 合并

cache.pin(page_id);  cache.unpin(page_id);
std::optional<int> victim = cache.evict_one(now);
std::size_t removed = cache.purge_expired(now);

cache.lookup(key);                 // Absent | Resident | Retained
const auto* hist = cache.history(key);  // 精确 HIST 环，供观测/测试
cache.size(); cache.used_bytes(); cache.retained_count(); cache.stats();
```

## 测试如何对比参考模型

- `SpecReference` 是同一规范的独立朴素实现（`unordered_map` + 线性扫描选择），与库共享同一套 CRP 环更新/决胜/RIP/容量语义但代码路径完全独立；差分模糊在随机 `K∈{1..4}`、`CRP∈{0,1,2,5,10}`、`RIP∈{0,2,5,20,1000}`、容量 `{0,4,8,16}`、历史上限 `{0,2,5,100}` 与随机操作流上，逐步比较驻留集合、`HIST` 向量、`LAST`、pin 计数、RIP 截止时间、负载值、字节账与逐次驱逐日志。
- 确定性场景用手算期望锁定题目四项能力：CRP 突发 5 读只推进一次 HIST（并校验 `correl_period` 累加值与 `<=CRP` 边界）；同一轨迹上 CRP 引擎驱逐突发页 B 而朴素无 CRP LRU-2 驱逐单次扫描页 C 的决策分叉；K=3 下不足 K 页的 `HIST[0]` 二级决胜与零级优先于满 K 旧时间戳页；RIP 内重访把 `HIST=[1100,0]` 推进为 `[1300,1100]` 并晋升、RIP 边界过期、历史表上限淘汰最老保留块且驻留 HIST 无损；Pin 与 CRP 保护跳过最小键页；变长权重一次驱逐多页与超大条目拒绝；K=1 退化为 CRP-LRU；20 页顺序扫描在 4 帧下严格 FIFO churn 且每页 HIST 仅一个独立时间戳。

## 边界与约束

- 库本身非线程安全；存储中间件应在外层以互斥/分片保护（策略逻辑无共享可变全局状态）。
- 淘汰选择为 O(驻留页数)，与论文概念伪代码一致；若未来需要超大驻留规模，可在不改变语义的前提下引入堆/有序索引。
- 仅使用 C++17 标准库；不依赖任何第三方库、网络或文件系统。
