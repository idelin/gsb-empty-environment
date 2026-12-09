# GSB 彩色配额森林精确求解组件

零第三方依赖的可嵌入 C++20 组件，求解无向带权边图上的：

- 图拟阵 `M_G`：选中边必须构成森林；自环永远不可选。
- 划分拟阵 `M_C`：每个色彩 `c` 选中边数不超过非负整数配额 `q_c`。

支持两种目标：

- `MaxWeight`：在所有可行公共独立集中最大化 `Σ w(e)`；空集始终可行，因此负权边不会进入纯最大权最优解。
- `MaxCardinalityThenWeight`：先最大化公共独立集基数，再在最大基数集合中最大化原权和。

组件同时输出 128 位精确总和与边权分裂证书 `w(e)=g(e)+c(e)`，并提供独立核验器。

## 目录

- `include/gsb/color_forest.hpp`：公共类型、输入校验、可行性检查、基数排序核验器、高层 `solve()` 与参考证书构造。
- `include/gsb/reusable_solver.hpp`：预配置 `SolverWorkspace` 与稳态无堆分配的 `ReusableSolver`。
- `include/gsb/certificate_fast.hpp`：压缩图/色彩约束的整数分裂证书构造器。
- `src/cli.cpp`：文本实例与 JSON/文本输出命令行。
- `bench/bench.cpp`：可复现的五万顶点/二十五万边级稀疏图、零权环、平行边和倾斜配额生成器。
- `tests/test_color_forest.cpp`：4000 个随机小例与子集枚举预言机对照，覆盖两种模式和两类证书。
- `tests/test_reusable.cpp`：2000 个随机小例、100 次重复求解、工作缓冲预算和紧凑引擎测试。
- `examples/`：三角形冲突、零配额/自环和全负基数模式示例。

## 构建与测试

要求支持 C++20 的 Clang/GCC 与 CMake 3.20+。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

或运行：

```bash
./scripts/run_checks.sh
```

CLI 文本格式为：

```text
<vertex_count> <color_count>
<quota_0> <quota_1> ... <quota_{color_count-1}>
<edge_count>
<u> <v> <color> <weight>
...
```

默认编号从 0 开始；输入使用 1-based 编号时传 `--one-based`。

```bash
./build/gsb_cli examples/triangle.txt --mode max-weight --json
./build/gsb_cli examples/negative-card.txt --mode card --json
```

## 嵌入 API

高频连续求解时，由宿主分配一次工作缓冲并复用：

```cpp
#include "gsb/color_forest.hpp"
#include "gsb/reusable_solver.hpp"

gsb::SolverWorkspace workspace(50000, 250000, 32);
gsb::ReusableSolver solver(workspace);

for (const auto& instance : instances) {
  gsb::Options options;
  options.mode = gsb::Mode::MaxWeight;
  gsb::ReusableSolveOutput answer = solver.solve(instance, options);
  if (answer.status != gsb::Status::Ok) { /* 处理非法输入或缓冲不足 */ }

  std::span<const int> selected(answer.selected, answer.selected_count);
  gsb::FeasibilityReport feasible = gsb::check_feasible(instance, selected);

  auto certificate = gsb::build_strict_certificate_fast(instance, selected);
  gsb::VerifyReport report = gsb::verify_certificate(
      instance, selected,
      certificate.graph_split, certificate.color_split,
      gsb::Mode::MaxWeight);
  // report.valid == true 时，原始对偶间隙严格为 0。
}
```

一次性调用可直接使用 `gsb::solve(input, options)`；该便捷接口内部创建匹配容量的工作区，并自动构造和核验证书。

## 证书语义

### 纯最大权模式

对每条边输出整数 `g[e]` 与 `c[e]`，满足 `g[e] + c[e] = w[e]`。核验器独立检查约束后，用固定 128 位键的 LSD 基数排序与 DSU 求 `g` 下最大权无约束森林，再按色彩配额求 `c` 下最大权配额子集；三者相等即零间隙。基数排序为常数 16 趟，DSU 为反阿克曼复杂度，核验为线性时间量级。

### 最大基数优先模式

当最大基数解必须包含负权边时，不可能要求无约束单侧最优集合仍包含该负权边。组件此时输出固定基数截断拟阵证书：核验器检查所选集合是 `g` 下最大权 `K` 边森林，以及 `c` 下最大权 `K` 边配额子集，`K` 为输出基数。`examples/negative-card.txt` 是全负单边示例。

## 正确性与稳健性

- 求解器使用规范交换图和逐基数增广路径，按节点权值代价选择最短/最大收益路径，并以确定性编号处理等权并列。
- 图侧交换通过当前森林父指针/路径关系生成；色彩侧用同色集合与辅助节点压缩完全交换关系。
- 势能 Dijkstra 用于非负约化搜索；检测到负约化时回退紧凑 SPFA，避免零权环和负边导致错误定稿。
- 总和、路径代价、势能和分裂均使用 `__int128`，避免 64 位累加溢出；十进制输出由 `gsb::to_string_i128` 完成。
- 显式拦截越界顶点/色彩编号、负配额、空指针和超过工作缓冲容量的输入。
- 测试覆盖零边图、全负图、零配额组、平行边、自环、非连通分量、等权环、倾斜配额和随机高压小图。
- 可复用引擎已在 Apple Clang AddressSanitizer + UndefinedBehaviorSanitizer 下通过。

## 工作内存

`SolverWorkspace` 在构造时一次性分配跨轮数组；稳态 `ReusableSolver::solve()` 不调用堆分配，输出选中列表使用预留容量。目标规模 `n=50000, m=250000, colors=32` 时工作缓冲约 `29.45 MB`，即约 `117.8 B/edge`，低于 `128 B/edge` 上限。色彩数接近边数的极端输入会增加 128 位势能/距离数组占用；宿主可通过 `workspace_bytes()` 配置容量。

## 基准

```bash
./build/gsb_bench 50000 250000 32 0 1 1
./build/gsb_bench 50000 250000 32 1 7 1
```

参数依次为顶点数、边数、色彩数、profile、随机种子、重复次数。Profile `0` 是随机稀疏带权图；profile `1` 含骨干链、多层嵌套交换环、零权并列和倾斜配额；profile `2` 含零配额/极倾斜配额。程序输出基数、128 位总和、耗时、工作缓冲字节数、每边字节数及 Dijkstra/SPFA 回退次数，并自检输出可行性。
