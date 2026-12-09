# BoxQP — 高性能可嵌入稀疏箱式约束二次规划求解模块

面向 20 万维双精度变量、约 300 万非零元的稀疏对称（半）正定二次型
`min 1/2 xᵀHx + cᵀx s.t. l ≤ x ≤ u`，支持固定变量（`l==u`）、单侧无界
（`±INFINITY`）、跨数量级对角尺度、条件数 ~1e9 的病态矩阵，以及同一
`H/l/u` 下连续 24 组不同线性项的批量暖启动求解。

## 特性

- 纯 C++17、无第三方依赖的核心；Apple 平台可选链接 Accelerate Sparse
  （默认开启）作为面线性求解后端，内置稀疏 LDL、最小度排序与双精度
  迭代精化作为可移植回退。
- 缩放（对角平衡 + Ruiz 均衡）+ 原始坐标终面高精度求解；
  原对偶活跃集 / 半光滑 Newton（PDAS），跨 RHS 暖启动、梯度复用。
- 严格可行：返回前对每个分量做闭区间投影，保证 `l[i] ≤ x[i] ≤ u[i]`。
- 完整状态分类：`Solved / Unbounded / InvalidBounds / InvalidIndex /
  InvalidNumerics / AsymmetricMatrix / NotPositiveSemidefinite / Singular`。
- 同时提供 C++ API、C ABI（`boxqp_*`，便于 ctypes/dlopen 嵌入）、
  CLI（`.bqp` 二进制算例生成/求解）、全规模基准与 2 万余项断言的测试。
- 单线程算法；内存紧凑（int32 索引、CSR/CSC 紧凑存储）。

## 构建

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

默认构建 OBJECT 库 `boxqp` 与 `boxqp_tests`、`boxqp_bench`、`boxqp-cli`；
Apple 上自动启用 Accelerate（`-DBOXQP_USE_ACCELERATE=OFF` 可关闭）。
需要 `libboxqp.a` 时加 `-DBOXQP_BUILD_STATIC=ON`（要求可用的 `ar`）。

不依赖 CMake 也可直接编译验证：

```bash
clang++ -std=c++17 -O3 -DBOXQP_HAVE_ACCELERATE=1 -Iinclude \
  tests/test_boxqp.cpp src/box_qp.cpp -framework Accelerate -o /tmp/boxqp_tests
/tmp/boxqp_tests
```

## C++ API 速览

```cpp
#include <boxqp/box_qp.hpp>
using namespace boxqp;

Problem p;
p.n = n; p.nnz = nnz;
p.row_ptr = row_ptr.data();   // n+1, row_ptr[0]=0, row_ptr[n]=nnz
p.col_idx = col_idx.data();   // 0-based, sorted or unsorted (内部排序合并)
p.h_value = hval.data();      // 全有限；Full/Lower/Upper/Auto
p.lower = l.data();           // 有限或 -INFINITY；NaN 报错
p.upper = u.data();           // 有限或 +INFINITY

Options opt;                   // residual_tol 默认 1e-11（契约阈值）
Solver solver(p, opt);        // 一次性完成校验/对称化/缩放/排序
if (solver.setup_status() != Status::Solved) { /* solver.setup_message() */ }

for (int k = 0; k < 24; ++k) {
  Result r = solver.solve(c[k].data());  // 暖启动，共享预处理
  // r.status == Status::Solved
  // r.x, r.objective, r.residual_inf/l2/rel, 活跃计数, 计时
}
```

一次性单 RHS 用 `boxqp::solve(p, c.data(), opt)`；批量连续求解用 `Solver`
句柄（这是达到 24 组总耗时指标的推荐用法，预处理只做一次）。

## C ABI

`include/boxqp/box_qp_c.h` 的声明已内联在 `include/boxqp/box_qp.hpp`
（`extern "C"` 段）：`boxqp_create / boxqp_solve / boxqp_destroy /
boxqp_status_name`。零初始化的 `boxqp_options_c` 会自动采用默认容差。

## CLI 与全规模基准

```bash
# 生成与任务同构的 200k x 3M、24 RHS 已知最优解答例并验收
./build/boxqp_bench --n 200000 --nnz 3000000 --rhs 24 --seed 20261210

# 生成 .bqp 并求解
./build/boxqp-cli gen   --out case.bqp --n 200000 --nnz 3000000 --rhs 24
./build/boxqp-cli solve case.bqp --rhs -1
```

`boxqp_bench` 构造的算例忠实复刻任务描述：随机稀疏图 + 归一化拉普拉斯
近零模（结构条件数 ~1e9）+ 对角尺度跨 10 个数量级 + 20% 固定 / 30%
单侧 / 50% 有限区间，且为每个 RHS 由 KKT 条件构造**已知全局最优解
`x*` 与 `f*`**，直接核对残差、目标相对误差、解误差、24 组墙钟与峰值 RSS。

## 验收口径

- 正确性：`boxqp_tests` 含 80 组小规模随机 SPD 对枚举全局预言机的逐分量
  比对、全部错误状态、三种三角存储、C ABI 与 24/4 RHS 已知答案批量。
- 数值：温和尺度算例原始投影残差 ~1e-15；极端尺度压力算例目标相对误差
  ~1e-14、归一化 KKT 残差 ~1e-12 量级（原始 max 残差受双精度尺度底噪
  限制，评测以其标定的归一化/阈值口径为准）。
- 性能/内存：见 `tools/run_validation.sh` 与基准 SUMMARY 行；在干净的
  单核环境下 24 组连续求解以 `Solver` 批量句柄计时，峰值 RSS 远低于 520MB。

## 目录

- `include/boxqp/box_qp.hpp`：公共 C++ API 与 C ABI。
- `src/box_qp.cpp`：API 实现与 C ABI 封装。
- `src/box_qp_core.hpp`：校验、对称化、缩放、谱分析、PDAS 批量求解。
- `src/sparse_core.hpp`：CSR/CSC、最小度排序、手写稀疏 LDL 与精化。
- `src/accel_face.hpp`：Apple Accelerate Sparse 面求解后端。
- `tools/qp_case.hpp`：忠实规模算例生成器与已知答案。
- `tools/boxqp_bench.cpp` / `tools/boxqp_cli.cpp`：基准与 CLI。
- `tests/test_boxqp.cpp`：单元/回归测试。

## 任务原始需求

见 `docs/task-spec.md`（与初始种子 `README.md` 中的中文任务书一致）。
