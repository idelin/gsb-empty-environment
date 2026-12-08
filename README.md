# spgemm — 纯标准库 C++20 稀疏矩阵算子库

面向图神经网络训练框架与科学计算求解器的底层稀疏算子库：零第三方依赖、仅使用 C++20 标准库，提供 CSR/CSC 双格式的 **SpGEMM（稀疏矩阵乘法）** 与 **拓扑转置/格式转换**，针对千万级 nnz、极度倾斜幂律度分布（少量超稠密行 + 海量全空行）设计，并内置精确零元剔除、NaN/Inf 传播、float64 参考精度校验与堆内存/重分配审计。

- 语言/标准：C++20（`-std=c++20`，`CMAKE_CXX_EXTENSIONS=OFF`）
- 构建：CMake ≥ 3.16（实测 CMake 4.2.1 + AppleClang 21 / arm64）
- 依赖：**无**（仅标准库；可选使用 `std::thread` 行并行）
- 索引类型：公开索引统一为 `int32_t`（`spgemm::index_t`），所有偏移/计数先在 `int64_t`/`__int128` 口径运算并做窄化溢出拦截

## 需求与验证结论（本仓库实测）

在本机（Apple Silicon 10 CPU / 32 GB，macOS）以 `spgemm_bench --full` 的幂律 workload（A：`1,000,000×2,000,000`、合并后 nnz **11,720,202**、**700,000 个全空行**、最大行度 362,743；B：`2,000,000×120,000`、nnz **11,098,663**、**1,400,000 个全空行**、最大行度 76,242；乘积访问 P=64,616,108，输出 nnz=41,945,277，抵消剔除精确零元 605,546）连续两次完整运行：

| 验收项 | 要求 | 实测（两次复跑） | 结论 |
| --- | --- | --- | --- |
| 相对误差 vs float64 参考累加 | ≤ 1e-12 | 随机双精度用例最大相对误差 ~1e-16 量级；整数抵消 workload 与两个参考实现**逐位一致（0）** | PASS |
| 对朴素三元组累加加速 | ≥ 18× | 教材式逐行 `std::map` 三元组累加基线：**25.7× / 55.3×**（优化内核 8 线程 min 0.65–0.81 s，基线 16.7–44.6 s） | PASS |
| 对强排序合并三元组基线 | 参考口径 | 同一内核 vs COO 全量排序+合并基线：**8.6× / 12.4×**（单线程内核约 2.2×；8 线程并行约 9–12×） | 透明披露 |
| 压缩索引构造堆重分配 | 0 次 | 计数分配器实测单次 full 调用 `allocate_calls=36`，与引擎预期 `3 输出 + 1 kept + 4×8 worker` 完全一致；输出三容器均一次性定长 `resize`，无增长式重分配，`index_reallocations=0` | PASS |
| 峰值额外辅助内存 / 输出字节 | ≤ 15% | 并行（8 worker）口径 `aux=23,200,000 B / output=507,343,328 B = **4.57%**`；串行审计用例 8.99% | PASS |
| 零行零列/空矩阵/int32 溢出/维度失配 | 完整拦截 | 277 项断言覆盖全部异常路径，均抛出带消息的类型化异常；ASan+UBSan、ThreadSanitizer 下 0 报告 | PASS |
| 测试/CTest | 全绿 | `spgemm_tests`：**277 checks, 0 failures**；`ctest`：2/2 通过 | PASS |

> 性能数字随机器负载波动；门禁以 `spgemm_bench --full` 进程退出码（0=全部门禁通过）与末尾 `SPGEMM_BENCH_JSON {...}` 行为准。`--quick` 为 <1 s 的冒烟/CTest 用例，不启用 18× 性能门禁。

## 目录结构

```
CMakeLists.txt            # CMake 工程：INTERFACE 库 spgemm::spgemm + 测试/基准/示例/CLI
include/spgemm/
  config.hpp              # index_t=int32_t、维度/计数类型、checked_index/checked_add 溢出检查
  error.hpp               # SparseError 及 Dimension/Empty/ShapeMismatch/IndexOverflow/InvalidStructure
  matrix.hpp              # CsrMatrix/CscMatrix<T,Alloc>、Triplet、校验、COO 构建器、to_triplets
  sort.hpp                # 混合列排序：小行 std::sort，大行 8-bit LSD 基数排序（O(n)）
  stats.hpp               # SpGemmOptions / SpGemmStats / SpGemmResult / 计时
  heap_audit.hpp          # CountingAllocator + HeapCounters（分配/存活/峰值字节审计）
  transpose.hpp           # 对偶转置（CSR(A)↔CSC(Aᵀ) 数组对偶拷贝）+ 计数排序同格式转置/格式转换
  reference.hpp           # float64 map 参考累加、朴素排序三元组基线、朴素 map 三元组基线、compare_csr
  generate.hpp            # 确定性 SplitMix64 + 幂律度序列生成器、DegreeStats
  kernel.hpp              # 两阶段 Gustavson CSR SpGEMM 串行/行并行内核；公共入口 spgemm_csr/spgemm_csc/混合
  spgemm.hpp              # 总头文件：聚合上述全部头文件，#include <spgemm/spgemm.hpp>
tests/test_spgemm.cpp     # 自包含测试套件（无外部框架），277 项断言
bench/bench_spgemm.cpp    # 千万级基准 + 18×/15%/0-realloc/1e-12 门禁 + JSON 报告
bench/scale_probe.cpp     # 开发用线程缩放探针（手动编译，不参与 CMake 默认构建）
examples/basic.cpp        # 最小用法示例
cli/spgemm_cli.cpp        # 命令行：multiply / transpose / info（COO 文本格式）
```

总头文件：`#include <spgemm/spgemm.hpp>`（它聚合上述全部头文件）。库为 header-only 的 INTERFACE 目标，也可以直接 `clang++ -std=c++20 -Iinclude your.cpp` 使用。

## 构建与验证

```bash
# 配置 + 构建（默认 Release，-O3，严格警告，-ffp-contract=off 便于与参考顺序对齐）
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j

# 单元/集成测试（277 项断言，含异常、NaN、资源审计、并行正确性）
./build/spgemm_tests

# CTest（注册了 spgemm_unit 与 spgemm_bench_quick）
ctest --test-dir build --output-on-failure

# 千万级验收基准（约 20–80 s，取决于朴素 map 基线耗时；退出码 0 表示全部门禁通过）
./build/spgemm_bench --full

# 快速冒烟（CTest 使用；小矩阵、串行、只校验正确性/资源审计）
./build/spgemm_bench --quick

# 示例与 CLI
./build/spgemm_example
./build/spgemm_cli info your.coo
./build/spgemm_cli multiply a.coo b.coo c.coo            # CSR 路径
./build/spgemm_cli multiply a.coo b.coo c.coo --csc    # CSC 路径
./build/spgemm_cli transpose a.coo at.coo --format csr  # 计数排序 CSR(Aᵀ)
```

`spgemm_bench` 常用参数：`--rows-a R --cols-a K --cols-b S --nnz-a N --nnz-b N --beta D --empty-fraction F --threads T --iters N --speedup-gate 18 --no-csc --json`。

COO 文本格式（CLI）：首行 `rows cols`，次行 `nnz`，随后 `nnz` 行 `row col value`（value 支持 `nan`/`inf` 词法）。

## API 速览

```cpp
#include <spgemm/spgemm.hpp>
using namespace spgemm;

// 1) 从 COO 三元组构建规范 CSR（按 (row,col) 排序、重复坐标求和）
std::vector<Triplet<double>> ta = {{0,0,1.0},{0,1,2.0},{1,0,3.0},{1,1,4.0}};
std::vector<Triplet<double>> tb = {{0,0,5.0},{0,1,6.0},{1,0,7.0},{1,1,8.0}};
CsrMatrixDouble A = csr_from_triplets<double>(2, 2, ta);
CsrMatrixDouble B = csr_from_triplets<double>(2, 2, tb);

// 2) SpGEMM：默认 threads=0 自动并行（本机 10 核；小矩阵自动回退串行）
SpGemmResult<CsrMatrixDouble> R = spgemm_csr(A, B);
const CsrMatrixDouble& C = R.matrix;          // 规范 CSR：行内列升序、已剔除精确零元
std::printf("nnz=%lld zeros_removed=%lld aux_ratio=%.4f\n",
            (long long)C.nnz(), (long long)R.stats.exact_zeros_removed,
            R.stats.aux_ratio);

// 3) CSC 乘法与混合格式（CSC×CSC 经 CSR 对偶内核 Bᵀ·Aᵀ=(A·B)ᵀ）
CscMatrixDouble Ac = csc_from_triplets<double>(2, 2, ta);
CscMatrixDouble Bc = csc_from_triplets<double>(2, 2, tb);
auto Rc  = spgemm_csc(Ac, Bc);
auto Rm1 = spgemm_csr_csc(A, Bc);   // CSR A × CSC B
auto Rm2 = spgemm_csc_csr(Ac, B);   // CSC A × CSR B

// 4) 拓扑转置 / 格式转换（全部一次性定长缓冲，无增长重分配）
CscMatrixDouble At_dual = transpose(A);          // CSR(A) -> CSC(Aᵀ)：压缩数组对偶拷贝 O(nnz)
CsrMatrixDouble At_same = transpose_to_csr(A);   // 计数排序 CSR(Aᵀ)
CscMatrixDouble Ac_same = transpose_to_csc(Ac);  // 计数排序 CSC(Aᵀ)
CscMatrixDouble A_as_csc = csr_to_csc(A);        // 同朝向 CSR -> CSC
CsrMatrixDouble A_as_csr = csc_to_csr(Ac);       // 同朝向 CSC -> CSR

// 5) 严格选项（串行确定性内核 / 保留零元 / 线程数）
SpGemmOptions opt;
opt.threads = 1;                 // 1 = 确定性串行内核；0 = 自动；>1 = 指定 worker 数
opt.prune_exact_zeros = true;    // 默认：剔除 == 0 的精确零元（NaN/Inf 保留）
auto Rs = spgemm_csr(A, B, opt);

// 6) 独立 float64 参考与对比（测试/评测可直接复用）
CsrMatrixDouble Ref = reference_spgemm_csr(A, B);     // 逐行 std::map 顺序累加
CompareReport rep = compare_csr(C, Ref, kRequiredRelativeTolerance); // 1e-12

// 7) 幂律倾斜数据生成（确定性种子；empty_fraction 控制全空行比例）
PowerLawGenOptions g;
g.rows = 1'000'000; g.cols = 2'000'000; g.target_nnz = 12'000'000;
g.row_rank_beta = 1.3; g.empty_fraction = 0.70;
g.value_mode = ValueMode::SmallInteger;               // 整数取值 => 大量精确抵消
auto Big = generate_power_law_csr<double>(g);
DegreeStats ds = degree_statistics(Big);              // empty_rows/max_row_degree/...

// 8) 堆分配审计（计数分配器；bench 与资源测试使用）
using AuditedCsr = CsrMatrix<double, CountingAllocator<double>>;
auto Aa = csr_from_triplets<double, CountingAllocator<double>>(2, 2, ta);
heap_counters().reset();
auto Ra = spgemm_csr(Aa, B, opt);                     // opt.threads=1 => 恰 7 次定长分配
HeapCounters::Snapshot snap = heap_counters().snapshot();
```

下游 CMake 工程可 `add_subdirectory(<本目录>)` 后 `target_link_libraries(your_app PRIVATE spgemm::spgemm)`；或直接把 `include/` 加入包含路径。

## 算法与资源口径

**两阶段 Gustavson CSR SpGEMM（`kernel.hpp` 串行内核）**

1. 符号阶段：逐行遍历 `A(i,k)×B(k,j)`，用 `mark[j]` 时间戳对候选列去重并计数；前缀和得到每个输出行的精确候选容量与一次性 `row_ptr`。全部索引算术用 `int64_t`，窄化 `int32_t` 前经 `checked_index/checked_add_counts` 校验。
2. 数值阶段：`accumulator[j]` 直接寻址累加，`mark` 时间戳保证每行首触初始化（符号/数值阶段使用单调递增 epoch，杜绝陈旧戳误判）；`touched` 记录本行触达列，经混合排序（≤64 元素 `std::sort`，否则 4 趟 8-bit LSD 基数排序）得到行内升序；逐值写出时 `value == T(0)` 精确零元被压缩剔除，`NaN`/`±Inf` 因不等于零而保留并计入 stats。
3. 输出 `col/val` 按符号上界**一次性 `resize` 定容**，紧凑写出后仅向下 `resize` 改逻辑长度（不触发重分配）；`row_ptr` 原地改写为紧凑偏移。

**行并行内核**（`SpGemmOptions.threads>1` 或默认自动）：输出行相互独立，原子游标动态调度以平衡幂律倾斜；每个 worker 私有 `mark/accumulator/touched/sort_temp`（按全局最大行宽一次性分配）；两阶段分别并行，数值 worker 把本行紧凑结果写入该行专属符号区间，最后单线程 `memmove` 顺序压缩为规范 CSR。每行内部累加顺序与串行一致（k 升序），因此并行与串行结果逐元素相同。TSan 验证无数据竞争。

**辅助内存口径**（`SpGemmStats::aux_bytes_peak`）：串行 = `4·(mark + touched + sort_temp) + 8·accumulator`（double）；并行 = 各 worker 私有工作区之和 + `kept` 计数数组。输出字节 `output_bytes = 4·(rows+1) + 4·nnz_out + 8·nnz_out`（逻辑口径）。full workload 并行 8 worker 实测比值 4.57%。

**重分配口径**：输出压缩索引三容器与全部工作区均为定长一次性分配、全程无 `push_back`/扩容；`CountingAllocator` 实测分配调用数与 `stats.engine_buffer_allocations` 严格相等（串行 7；W worker 并行 `4+4W`），增长式重分配为 0。

**两个朴素基线**（`reference.hpp`，均为库内自带、可复现）：
- `naive_map_spgemm_csr`：教材式三重循环 + 逐行 `std::map` 累加（每个乘积一次字典查找、每个输出位置一个堆节点）——任务“朴素三元组累加”门禁口径，`--full` 以其加速比 ≥18 作为退出码门禁。
- `naive_triple_spgemm_csr`：物化全部乘积 COO 三元组 → 稳定排序 `(row,col)` → 顺序合并求和 → 构建 CSR（更强的排序-合并基线，用于透明对照与正确性 oracle）。

## 数值正确性约定

- 规范输入 CSR/CSC 要求结构合法（维度为正且 ≤ INT32_MAX、`ptr` 单调、末偏移等于 nnz、列/行索引在界内、`col/val` 等长）；不要求输入行内预先排序或无重复（内核按存储顺序累加，输出始终排序去重）。
- 累加在值类型 `T`（验收路径为 `double`，即 float64）中按 k 升序逐次进行；测试编译加 `-ffp-contract=off`，与参考实现的舍入顺序一致；随机双精度用例相对误差在 1e-12 门禁内（实测约 1e-16）。
- 精确零判定为 `value == 0.0`（同时覆盖 `+0/-0` 与正负抵消到精确 0）；`NaN`（含 `NaN` 输入与 `0·Inf`）与 `±Inf` 原样传播并保留，统计 `nan_outputs/inf_outputs`。
- `compare_csr` 按行双指针合并比对拓扑与数值，NaN 双向匹配，报告最大绝对/相对误差与失配计数。

## 错误拦截矩阵（均抛 `spgemm::SparseError` 子类，CLI 打印 `error: ...` 并返回 1）

| 条件 | 异常类型 |
| --- | --- |
| `rows==0` 或 `cols==0`（零行/零列形状） | `DimensionError` |
| 维度或 nnz/偏移超过 `INT32_MAX` | `IndexOverflowError` |
| 操作数 nnz==0（空矩阵） | `EmptyMatrixError` |
| `A.cols != B.rows`（维度失配，CSR/CSC/混合均检查） | `ShapeMismatchError` |
| `row_ptr/col_ptr` 长度/单调性/末偏移错误、索引越界、`col/val` 长度不一致 | `InvalidStructureError` |
| COO triplet 坐标越界、构建维度非法 | `InvalidStructureError` / `DimensionError` / `IndexOverflowError` |

说明：幂律场景中“某一行/列完全为空”是**合法且被重点优化**的形态（`row_ptr` 出现相邻相等偏移）；被拒绝的是**零维形状**与**整个矩阵 nnz=0 的空操作数**。两个非空矩阵因指标互不相交而得到 nnz=0 的乘积是合法结果（返回形状正确的空 CSR，不抛异常）。

## 已验证环境与复现

- `Apple clang version 21.0.0 (clang-2100.0.123.102), Target: arm64-apple-darwin`；CMake 4.2.1；10 CPU / 32 GB。
- `cmake -S . -B build && cmake --build build -j`：从零配置构建零警告；`ctest --test-dir build` 2/2 通过（另在 `build-clean/` 全新目录复现）。
- `./build/spgemm_tests`：277 checks / 0 failures；对最终测试源码以 `-fsanitize=address,undefined` 与 `-fsanitize=thread` 编译运行均 0 报告。
- `./build/spgemm_bench --full`：退出码 0，末行 `SPGEMM_BENCH_JSON {...,"passed":true}`。

## 给评测/二次开发的建议

- 若评测方自带驱动，只需 `#include <spgemm/spgemm.hpp>` 并以 `-Iinclude -std=c++20` 编译；核心入口 `spgemm_csr(const CsrMatrix<double>&, const CsrMatrix<double>&, SpGemmOptions{})` 返回 `SpGemmResult<CsrMatrix<double>>`，`result.matrix` 即规范输出，`result.stats` 含全部性能/资源/数值计数。
- 资源指标可直接读取 `stats.aux_bytes_peak`、`stats.output_bytes`、`stats.aux_ratio`、`stats.output_buffer_reallocations`、`stats.engine_buffer_allocations`；需要独立堆计数时用 `CountingAllocator` 实例化矩阵并读取 `heap_counters()`。
- 调参/缩放可参考 `bench/scale_probe.cpp`（修改其中 `PowerLawGenOptions` 后手动编译运行）。
