# GSB Sliding Window Stats — C++20 滑动时间窗统计引擎

可嵌入的 **C++20 纯标准库** 滑动时间窗统计引擎（CMake 工程，无第三方依赖）。
面向实时监控指标引擎与风控特征流水线：支持乱序（out-of-order）非单调时间戳持续
写入、按推进水位线（watermark）批量淘汰过期事件，并对任意指定子时间区间即时返回
**精确**求和、极值与 P50/P95/P99（及任意分位）。

性能目标：千万级混合写入/淘汰/查询压测中，均摊单次操作 **≤ 180 ns**，相对“每次
截取后全量 `std::sort` 重排”的朴素统计 **提速 ≥ 40×**；过期事件随水位线淘汰即时
释放内存，无历史空桶滞留。实测与正确性证据见 [`docs/benchmark-results.md`](docs/benchmark-results.md)。

## 特性与语义保证

- **乱序写入**：时间戳为任意 `int64_t` tick（单位自定义，如纳秒），按
  `floor(ts / bucket_ticks)` 落入对齐时间桶；负时间戳使用数学 floor 除法。
- **相同时间戳多重集**：每个样本都保留，桶内有序键是带重复的 multiset，淘汰时按
  样本逐键精确删除一个匹配项。
- **IEEE-754 负零规范化**：写入时 `-0.0` 统一规范化为 `+0.0`（位模式 `0x0…0`），
  保证多重集/分位/求和稳定；NaN 规范化为单一 quiet NaN（确定性，不崩溃）。
- **float64 数值稳定**：桶内与查询级均使用 Kahan 补偿求和；分位基于保序的
  double↔uint64 位映射在整数键上排序/选择，再精确还原。
- **精确分位约定**：线性插值（numpy `linear` / R type-7）：
  `h = p*(n-1); i=floor(h); f=h-i; q = sorted[i] + f*(sorted[i+1]-sorted[i])`，
  与全量朴素排序结果位级一致（测试逐字段 `bit_cast` 比较）。
- **空区间 / 倒序区间**：返回 `count=0`、`sum=0.0`、`min/max/p*=NaN`。
- **全同值极端偏斜**：任意长度全相等序列所有分位等于该值（含混合 ±0）。
- **水位线淘汰**：`advance_watermark(w)` 精确删除所有 `ts <= w` 的存活样本；
  整桶过期立即销毁并释放 vector 后备内存，跨水位线的单个边界桶做精确压缩后重建
  小聚合；桶为空即从哈希表与有序索引移除。水位线按单调处理（更小的调用为 no-op）。
  对“水位线推进之后才到达、且 `ts <= watermark`”的迟到样本，插入时即丢弃（过期
  晚到数据），保证查询与内存始终一致。
- **内存实时释放**：`window_bytes()`/`tracked_bytes()` 可观测；淘汰后桶数与缓冲
  字节显著下降，测试断言无空桶滞留且窗口内存下降一个数量级。
- **单线程**：引擎不内置锁；多线程共享需外部同步（压测与典型嵌入用法均为单线程）。

## 目录结构

```
include/gsb/sliding_window_stats.hpp   # 公共 API（唯一需要 include 的头）
src/sliding_window_stats.cpp           # 实现（静态库 gsb_window）
examples/basic_usage.cpp               # 可运行用法示例（目标 gsb_example）
tests/test_correctness.cpp             # 87,929 项断言的差分/边界测试（gsb_tests）
tests/test_smoke_bench.cpp             # CTest 快速冒烟压测（gsb_test_smoke_bench）
bench/bench_main.cpp                   # 10M 验收压测 + 40x 朴素基线对比（gsb_bench）
bench/naive_reference.hpp              # 朴素“截取+排序”基线
scripts/run_checks.sh                  # 配置+构建+CTest+示例
scripts/run_acceptance.sh             # 构建并运行 10M 门禁
docs/benchmark-results.md              # 实测结果与复现记录
CMakeLists.txt
```

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++20 的编译器（Apple clang 14+/Clang 16+/GCC 12+）。
本仓库在 Apple clang 21（macOS arm64）+ CMake 4.2 上验证，Release 零警告。

```bash
# 一键：配置 / 构建 / CTest / 运行示例（会自动适配沙箱内的 CLT 工具链路径）
./scripts/run_checks.sh

# 或手动：
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/gsb_example

# 10M 验收压测（含 180ns 与 40x 门禁，失败返回非零）
./scripts/run_acceptance.sh
# 也可：./build/gsb_bench --full | tee bench.log
./build/gsb_bench --quick          # 1M 快速冒烟
./build/gsb_bench --profile        # 分项平均延迟
```

> 若系统默认 `clang++`/`ar` 是失效的 xcode-select shim，`scripts/*.sh` 会把
> `run-1/gsb-single-*/bin` 与 `/Library/Developer/CommandLineTools/usr/bin`
> 前置到 `PATH`；CMakeLists 也会在 Apple 平台把 `CMAKE_AR/RANLIB` 指向真实 CLT。

Sanitizer 验证（可选）：

```bash
cmake -S . -B build-san -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-san --target gsb_tests -j
ASAN_OPTIONS=detect_leaks=0 ./build-san/gsb_tests   # macOS arm64 不支持 LSan
```

## 快速使用

```cpp
#include "gsb/sliding_window_stats.hpp"

gsb::SlidingWindowStats engine(/*bucket_ticks=*/32000);

engine.insert(1'000'000, 12.5);          // 时间戳可乱序、可重复
engine.insert(900'000, -0.0);            // -0 被规范化为 +0
engine.insert(1'050'000, 99.0);

engine.advance_watermark(950'000);       // 淘汰 ts <= 950000 的事件并释放内存

gsb::WindowStats s = engine.query(900'000, 1'100'000); // 闭区间 [from, to]
// s.count / s.sum / s.min / s.max / s.p50 / s.p95 / s.p99
double q90 = engine.quantile(900'000, 1'100'000, 0.90);

engine.size();          // 存活样本数
engine.bucket_count();  // 非空时间桶数（无空桶滞留）
engine.window_bytes();  // 桶+索引自有字节数（内存释放观测）
engine.clear();         // 清空并释放全部桶存储
```

作为静态库嵌入：`add_subdirectory(<this repo>)` 后
`target_link_libraries(your_app PRIVATE gsb::window)`，并
`target_include_directories(... PRIVATE <repo>/include)`；也可直接把
`include/gsb/sliding_window_stats.hpp` 与 `src/sliding_window_stats.cpp`
加入目标（仅需 C++20 标准库）。

## 实现要点

- **时间桶 + 双层索引**：`BucketTable` 是自定义开放寻址扁平哈希表
  （线性探测 + 墓碑 + 阈值 rehash），提供热路径 O(1) 期望的 key→`Bucket*`；
  `std::set<IndexEntry{key,bucket*}>` 只在新建桶时插入一次，负责按 key 的区间
  枚举与水位线前缀淘汰。`Bucket` 持有 `raw: vector<Sample{ts,value}>`（边界精确
  时间过滤）与 `keys: vector<uint64_t>`（保序键、升序 multiset，写入时
  `lower_bound`+`insert`，桶规模通常 ~16–64，移位代价低）。
- **保序键映射**：对 double 位模式做标准符号位变换（负数全翻转、正数翻转符号位），
  使 uint64 键序与数值序（含 ±inf、规范化后的 ±0）完全一致；分位在整数键上排序后
  还原 double 并按统一公式插值，保证与朴素排序位级一致。
- **查询路径**：按 `[floor(from/W), floor(to/W)]` 枚举桶；完全覆盖的桶直接复用
  有序键与桶级 Kahan 和；至多两个端点桶扫描 raw 做精确时间过滤。拼接后对小集合用
  优化 `std::sort`，并保留“单一整桶直读”快路径（实测 ~90–120 ns）。聚合求和使用
  查询级 Kahan。
- **淘汰路径**：从有序索引头部批量删除 `end <= watermark` 的整桶（`delete Bucket`
  释放两个 vector）；对唯一跨水位线边界桶做 multiset 感知的逐键删除 + 原地压缩 raw
  + 重建 Kahan/极值；桶空即移除。总摊销复杂度与“被淘汰事件数 + 水位线调用数”同阶。
- **性能取向**：热路径全为连续数组与少量整数二分，无逐操作堆分配（查询 scratch
  与边界存储为可复用 mutable 缓冲）；Release `-O3` 下写/水位线/单桶查询均为
  百纳秒级。详细实测与噪声说明见 [`docs/benchmark-results.md`](docs/benchmark-results.md)。

## 测试与验收

- `gsb_tests`：内置朴素 oracle（扁平向量 + 同样的水位线语义 + `std::sort` + 相同
  插值），随机乱序差分覆盖 6 种桶宽与多种子，断言分位/极值位级相等、求和在稳定
  容差内；外加全部边界用例。共 87,929 项断言。
- `gsb_bench`：确定性 10M 混合流，输出 `amortized_ns_per_op` 与门禁结论，并把
  JSON 写入 `gsb_bench_results.json`；对比阶段逐查询校验引擎与朴素结果
  （`mismatches=0`）并报告端到端/sort-kernel 两种加速比。
- CTest 注册 `correctness` 与 `bench_smoke`；`scripts/run_checks.sh` 一键全绿。

## 许可

本工程仅使用 C++20 标准库，可按所属任务/仓库许可嵌入使用。
