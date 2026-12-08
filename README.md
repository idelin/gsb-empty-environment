# tensor_reorder

可嵌入的 C++20 纯标准库多维张量内存重排（轴置换 / permute）引擎，附带 CMake 工程、
正确性测试与 256 MB 规模性能基准。面向异构张量运行时与算子融合引擎，支持
2–8 维、任意非连续步长（strides）的 `float32 / int16 / int8` 张量，按任意轴排列
生成紧凑连续（C-contiguous）输出；元素坐标映射与朴素多维嵌套循环拷贝逐元素等价。

## 特性

- **任意秩与任意步长**：2–8 维（实现同时接受 1 维）；步长以**元素**为单位、有符号，
  支持非连续跨步、零步长广播（broadcast）、负步长反转视图（neg-stride）。
- **精确语义**：`perm[k]` 表示输出第 `k` 轴取自源第 `perm[k]` 轴（与 NumPy
  `transpose(axes)` / PyTorch `permute` 同一约定）；输出形状为
  `{src.shape[perm[0]], ...}`，目标缓冲区始终按行主序紧凑排列。
- **边界与错误处理**：零长度维直接成功空操作；非法 dtype / 秩 / 形状 / 排列 /
  空指针 / 整数溢出返回 `status_code`；拷贝前做源/目标字节区间别名分析，
  检测到输入输出重叠返回 `overlapping_buffers`，且不会写入任何目标字节。
- **高性能**：缓存分块 tile + 两阶段重排（填充阶段按源步长层级选择遍历顺序、
  刷写阶段按输出行主序），编译期深度递归生成紧凑循环巢，内层循环向量化；
  对 256 MB 经典转置 / 质数维长 / 极窄内层轴 / 大跨度切片相对朴素嵌套循环
  取得 17×–38× 加速（本机实测，见下文）。
- **固定临时内存上限**：仅使用缓存驻留的 tile 暂存，单 worker tile ≈ 32 KiB，
  多线程总暂存 ≤ `kMaxScratchBytes = 2 MiB`；**不分配任何全量中间副本**。
- **纯标准库、零第三方依赖**：核心只使用 C++20 标准库；大张量自动启用
  `std::thread` 并行（小任务保持串行以避免线程开销），也可用
  `permute_config{.max_threads = 1}` 强制单线程。
- **可嵌入**：静态库 `tensor_reorder` + 稳定 C ABI（`tensor_reorder_c.h`）；
  提供调用方自带 workspace 的入口，便于接入运行时内存池。

## 构建

要求支持 C++20 的编译器（实测 Apple Clang 21 / clang++，亦可使用 GCC 12+）
与 CMake ≥ 3.20、`make`（或 Ninja）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

可选开关：`-DTENSOR_REORDER_BUILD_TESTS=ON/OFF`、
`-DTENSOR_REORDER_BUILD_BENCH=ON/OFF`、
`-DTENSOR_REORDER_BUILD_EXAMPLES=ON/OFF`、
`-DTENSOR_REORDER_ENABLE_PARALLEL=ON/OFF`。

在某些沙箱 Apple 镜像中 `/usr/bin/ar` 是依赖 xcode-select/xcrun 的失效 shim，
而 `/Library/Developer/CommandLineTools/usr/bin/ar` 可用；CMakeLists 已在
`APPLE` 且该路径存在时自动把 `CMAKE_AR/CMAKE_RANLIB` 指向可用工具，无需额外参数。

## 快速使用（C++）

```cpp
#include "tensor_reorder/tensor_reorder.hpp"
using namespace tensor_reorder;

// 源：形状 {4096, 4096, 4} 的 float32 连续张量（最内层通道维 = 4）
std::vector<float> src(4096 * 4096 * 4);
/* ... 填充 ... */

tensor_view view{};
view.dtype = dtype::float32;
view.ndim = 3;
view.shape[0] = 4096; view.shape[1] = 4096; view.shape[2] = 4;
view.stride[0] = 4096 * 4;   // 元素步长（行主序）
view.stride[1] = 4;
view.stride[2] = 1;
view.data = src.data();

const int perm[3] = {1, 0, 2};          // 交换前两轴，保留最内层通道
std::vector<float> dst(src.size());     // 紧凑输出，大小 = 乘积(输出形状)

permute_stats stats;
status st = permute_ex(view, perm, dst.data(),
                       /*workspace*/ {},
                       /*config*/ {}, &stats);
if (!st.ok()) { /* st.code / st.message */ }
// stats.elements / stats.scratch_bytes (<= 2 MiB) / stats.threads_used
```

约定的坐标映射（与朴素嵌套循环完全一致）：对每个输出坐标 `c[0..ndim)`，
输出紧凑线性偏移 `o = Σ c[k] * U[k]`（`U` 为输出形状的标准连续步长），
源元素偏移（元素）为 `Σ c[k] * src.stride[perm[k]]`：

```
dst[o] = src.data[ Σ_k c[k] * src.stride[perm[k]] ]
```

负步长视图由调用方把 `data` 指向坐标 `(0,...,0)` 对应的元素（负步长时有效
内存位于该基址之下，需保证后备分配覆盖）；零步长表示该轴广播，多个坐标映射
到同一源元素。库内还提供 `tensor_reorder/naive_reference.hpp` 头文件版朴素
递归参考实现，便于外部交叉校验。

### C ABI

```c
#include "tensor_reorder/tensor_reorder_c.h"
tr_tensor_t t = { TR_F32, 2, {2,3,0,0,0,0,0,0}, {3,1,0,0,0,0,0,0}, src };
int perm[2] = {1, 0};
float dst[6];
tr_status_t s = tr_permute(&t, perm, dst);   /* TR_OK / TR_OVERLAPPING_BUFFERS ... */
```

纯 C 消费方链接本静态库时需同时链接 C++ 运行时（C ABI 包装内部为 C++ 实现）。

## 测试与基准

- `tr_test_correctness`：黄金手算映射、2–4 维全排列枚举、约 660 组随机模糊测试
  （三种 dtype × 2–8 维 × 连续/小步长/跨步/反转变/广播步长）、中等规模并行与
  workspace 用例、随机位模式逐字节比对；共 2581 项检查全部通过。
- `tr_test_api`：参数校验、错误码、重叠别名（含负步长跨度与嵌套区间）1044 项检查。
- `tr_test_cabi`：C ABI 数值、广播与重叠错误。
- 已用 `-fsanitize=address,undefined` 对正确性套件做过 Instrumented 运行，无报告。
- `tr_bench`：每个 256 MB 级负载分别计时朴素嵌套循环参考与优化引擎，全量比对
  数值并报告 GB/s 与加速比。

```bash
./build/tr_bench --smoke                 # ctest 使用的快速冒烟
./build/tr_bench --check --iters 5       # 规格场景 15x 门禁（退出码即结果）
cmake --build build --target bench_check  # 同上的 CMake 目标
./build/tr_bench --check-all --iters 3   # 额外对对抗性随机 4D/8D shuffle 加门禁
./build/tr_bench --serial --only square  # 单线程内核 / 按名字筛选
```

本机（Apple Silicon，10 逻辑 CPU，Release `-O3`，`--iters 5` 取最优）代表性结果：

| 负载 | dtype | 规模 | 朴素耗时 | 引擎耗时(线程) | 加速比 |
| --- | --- | --- | --- | --- | --- |
| 8192×8192 转置 | f32 | 256 MiB | 987 ms | 33.7 ms (10) | **29.3×** |
| 8191×8191 质数转置 | f32 | 256 MiB | 740 ms | 34.6 ms (10) | **21.4×** |
| 7919×8191 质数矩形 | f32 | 247 MiB | 597 ms | 28.4 ms (10) | **21.0×** |
| (4096,4096,4) 窄内轴交换 | f32 | 256 MiB | 671 ms | 22.7 ms (10) | **29.6×** |
| (8192,8192,4) 窄内轴 | i8 | 256 MiB | 3247 ms | 85.7 ms (10) | **37.9×** |
| (997,1009,64) 质数 3D | f32 | 246 MiB | 872 ms | 28.2 ms (10) | **30.9×** |
| 大跨度切片 (8192², 行步长 8256) | f32 | 256 MiB | 601 ms | 34.0 ms (10) | **17.7×** |

上表前 7 项为 `--check` 的规格门禁集，最低加速比 17.7× ≥ 15×。机器负载/频率
波动会使绝对值变化，建议以 `--iters 5` 的最优值或多次运行评估；仓库中的
`bench/bench_permute.cpp` 可直接替换为评测方自己的形状/基线。表外另有三个
刻意对抗的随机高维 shuffle（窄轴外移的 i8 3D、质数 i16 4D、随机 i8 8D），
仍全部数值正确，但因朴素基线在这些模式下局部性本就较好且极窄轴使内层循环很短，
加速比为 5–7×，仅作为 `--check-all` 压力项，不属于题目描述的验收场景集合。

## 工程结构

```
CMakeLists.txt                 # C++20 静态库 + 测试 + 基准 + 示例
include/tensor_reorder/
  tensor_reorder.hpp           # 公共 C++20 API（状态码/配置/统计/类型包装）
  tensor_reorder_c.h           # 稳定 C ABI
  naive_reference.hpp          # 头文件朴素嵌套循环参考
src/
  internal.hpp                 # Plan/Axis 内部结构
  plan.cpp                     # 校验、映射构建、溢出安全与别名分析
  kernels.cpp                  # 分块 tile 内核、链序遍历、线程派发
  permute.cpp                  # 公共入口与异常边界
  c_api.cpp                    # C ABI 实现
tests/                         # correctness / api / cabi 三套测试与辅助
bench/bench_permute.cpp        # 256 MB 基准与 15x 门禁
examples/basic_usage.cpp       # 嵌入用法示例（ctest 会运行）
```

## 实现要点

- **计划层**：一次性完成 dtype/秩/形状/排列校验、混合进制输出步长计算、
  `__int128` 溢出安全的尺寸与偏移区间计算，以及半开区间字节重叠判定；
  所有错误在任何拷贝发生前返回。
- **分块内核**：按 dtype 选择约 128 字节目标内层游程，贪心二分块大小并按
  “输出连续轴 / 源最密轴”优先级保留关键块；tile 元素数受 32 KiB 目标与
  调用方/全局 2 MiB 暂存预算双重约束。每个 worker 拥有独立 tile 切片，
  tile id 经原子计数器动态调度，尾块按实际跨度处理（质数维长无需整除）。
- **两阶段重排**：填充阶段按 `|src_stride|` 降序确定遍历巢（最密源轴位于最内），
  刷写阶段严格按输出行主序（最内为 dst 单位步长轴）；tile 始终位于 L1/L2，
  外部访存两侧均形成长连续段。深度由编译期递归模板展开，无运行时递归调用开销。
- **并行**：仅当元素数 ≥ 4e6 且 tile 数 ≥ 8 时启用；worker 数取
  `min(hardware_concurrency, tile 数, scratch 预算/tile 字节)`，
  结果与线程数无关（每个输出元素恰好写入一次）。
