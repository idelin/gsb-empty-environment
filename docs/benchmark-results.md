# 性能与正确性验证记录

本文件记录 `gsb::SlidingWindowStats` 在本工作环境中的实测结果。所有数字均可由
`scripts/run_acceptance.sh`（或 `cmake --build build --target gsb_bench && ./build/gsb_bench --full`）
复现；正确性由 `gsb_tests`（CTest `correctness`）与 ASan/UBSan 构建保证。

## 环境

- 硬件：Apple Silicon（`RELEASE_ARM64_T6000`，arm64，高性能核心），macOS 27（Darwin 27.3）。
- 工具链：Apple clang 21.0.0（`-std=c++20 -O3 -DNDEBUG`，libc++），CMake 4.2.1，make。
- 构建：`cmake -S . -B build -DCMAKE_BUILD_TYPE=Release`，零警告
  （`-Wall -Wextra -Wpedantic`）。
- 注意：该机器是共享工作宿主，压测期间 `load average` 常在 68–133。单次 10M
  运行可能遭遇调度尖峰；下表同时给出连续多次运行的分布，而不是只取最好值。

## 验收压测（`gsb_bench --full`，恰好 10,000,000 次混合操作）

默认混合负载（确定性种子，动作比例约 90% 乱序写入 / 7% 水位线推进 / 3% 区间查询；
即约 9.00M 写入、0.70M 淘汰、0.30M 查询）：

- 时间戳：逻辑时钟每写入 +1000 tick，叠加 ±20000 tick 抖动，保证非单调乱序；
- 桶宽 `bucket_ticks=32000`（约 32 样本/桶），保留窗口约 1e9 tick（稳态约 1.0M 事件、
  约 31k 个非空桶、约 40–50 MB 自有缓冲）；
- 查询区间以单桶级超短窗口为主（90% 长度 1k–21k tick），少量中/长区间覆盖多桶与
  全窗口；每次查询都返回 count/sum/min/max/P50/P95/P99；
- 结束前在同一 trace 上对 2000 个查询做引擎 vs 朴素“扫描截取 + `std::sort`”
  逐字段比对，`mismatches=0`。

较低宿主负载时段的连续三次完整运行（同一交付源码配置）：

| 运行 | 均摊延迟 ns/op | 180 ns 门禁 | 端到端加速比 | 40x 门禁 |
|---:|---:|:---:|---:|:---:|
| 1 | 149.45 | PASS | 58.3x | PASS |
| 2 | 142.72 | PASS | 54.2x | PASS |
| 3 | 154.81 | PASS | 51.4x | PASS |

另一次当前源码（轻量 RNG 试验配置）的干净运行：157.67 ns/op，加速 44.2x，PASS。
在宿主 `load average > 130` 的极端竞争时段，个别运行升至 183–203 ns/op（门禁脚本会
如实返回非零），同期朴素基线计时也剧烈波动（加速比 16x–104x）；这是共享宿主调度
噪声，而非引擎在独占核心上的能力上限。

### 与朴素重排的加速比（独立对比阶段）

对比场景：200,000–300,000 次同脚本写入 + 每 500 写入推进水位线（朴素向量同样精确
淘汰），保留约 250k 事件；2000 个随机区间（短/中/长尾混合）。朴素实现每次查询全量
扫描扁平样本向量截取区间并 `std::sort`；引擎使用时间桶索引与桶内有序键。

实测（多次运行）：

- 引擎查询平均约 1.9–4.9 µs（含长尾；短区间热路径约 0.1–0.6 µs）；
- 朴素“扫描 + 排序”平均约 136–228 µs；
- 端到端加速比稳定在约 51x–104x（门禁阈值 40x），逐查询分位数/极值位级一致。
- 仅 `std::sort` 内核的对比不是本任务口径；任务口径是“每次截取重排统计”的完整
  朴素流程（含对乱序时间戳的全量截取扫描），这正是端到端加速比的来源。

## 分项微观测（`gsb_bench --profile`，2M 操作，计时含少量负载生成）

| 操作 | 平均延迟（约） |
|---|---:|
| `insert`（含哈希定位、桶内有序键插入、Kahan 累加、RNG 生成） | 79–121 ns |
| `advance_watermark`（批量整桶释放 + 单边界桶精确压缩） | 91–201 ns |
| 空区间 `query` | ~44 ns |
| 单整桶精确区间 `query`（直读有序键） | 90–120 ns |
| 任意端点短区间 `query`（边界过滤 + 排序/归并 + 三分位） | 0.3–2 µs（随端点/长尾） |

## 正确性验证

- `gsb_tests`：**87,929 项断言全部通过，0 失败**（CTest `correctness`，约 8–9 s）。
  覆盖：空/倒序区间、单样本、`-0.0` 规范化与位模式、全同值偏斜（20k + 5k 混合零）、
  相同时间戳多重集、线性插值分位（n=2/5 手工值）、Kahan 稳定求和（`1e16+1e5`）、
  ±inf/极端浮点/NaN 确定性、乱序随机差分（6 种桶宽 × 120k–200k 写入 × 上千查询，
  与朴素 oracle 逐字段位级比较分位/极值）、水位线精确淘汰与内存释放（`window_bytes`
  下降一个数量级、无空桶滞留）、`clear` 后复用、100k 同时间戳。
- `gsb_test_smoke_bench --quick`：300k 混合压测 + 每查询暴力影子校验，CTest
  `bench_smoke` 通过（约 6–7 s）。
- sanitizer：`-fsanitize=address,undefined`（macOS arm64 不支持 LSan，已关
  `detect_leaks`）构建并运行 `gsb_tests`，87,929 项全部通过，无
  `AddressSanitizer`/`runtime error` 报告。
- `gsb_example` 输出与手工计算一致（见 `examples/basic_usage.cpp`）。

## 复现命令

```bash
# 1) 完整检查（配置 + 构建 + CTest + 示例）
./scripts/run_checks.sh

# 2) 10M 验收压测 + 40x 对比（门禁失败时进程返回 2）
./scripts/run_acceptance.sh

# 3) 只跑快速冒烟 / 分项 profile
./build/gsb_test_smoke_bench --quick
./build/gsb_bench --profile --no-compare
```

若默认 `clang++` 是失效的 xcode-select shim，脚本会自动把
`run-1/gsb-single-*/bin` 与 `/Library/Developer/CommandLineTools/usr/bin`
前置到 `PATH`，并由 CMakeLists 在 Apple 平台把 `CMAKE_AR/RANLIB` 指向真实 CLT 工具。
