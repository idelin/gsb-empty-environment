# tdr — 超大型时变路网实时路径计算模块

面向 25 万顶点 / 70 万条时变有向弧 / 逾 800 万分段线性折点、4000 组
批量查询的 C++17 高性能模块。支持：

- 精确出发时刻的最早到达时刻与可逐步复核的路径、逐节点等待；
- 给定出发时间区间求最小总行程耗时的精确最优出发时刻 `x*`；
- 非 FIFO（晚出发反早到达）弧 + 节点等待的正确处理（等待包络算子 +
  单调标号设定）；
- 严格输入校验与结构化错误码（非递增折点、负通行耗时、非法区间、
  越界顶点、不可达）；
- 紧凑 CSR + 折点 SoA 池、radix heap、ALT/坐标 A*、跨查询复用工作区；
- C++ API、稳定 C ABI、`tdr` CLI（文本/二进制协议、内置规模生成器与
  基准、独立路径复核、CTest）。

任务原始描述见 [`docs/TASK.md`](docs/TASK.md)，协议见
[`docs/PROTOCOL.md`](docs/PROTOCOL.md)，算法与 API 见
[`docs/API.md`](docs/API.md)。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/tdr selftest
```

依赖仅 C++17 工具链与 CMake ≥ 3.16（已用 Apple clang 21 / CMake 4.2 在
macOS arm64 验证；Linux x86_64 同样适用）。本仓库的 `CMakeLists.txt`
在 `/usr/bin/ar` 的 xcode shim 不可用时会自动改用
`/Library/Developer/CommandLineTools/usr/bin/ar`；在正常工具链上不受影响。

## 快速使用

```bash
# 内置 250k/700k/约 8.5M 折点 + 4000 混合查询基准（默认高频短途剖面）
./build/tdr bench --full

# 生成自己的网络与查询
./build/tdr gen --n 250000 --m 700000 --q 4000 \
    --net net.tdr --queries q.txt

# 求解并复核
./build/tdr solve net.tdr q.txt --out result.json --verify
./build/tdr check net.tdr q.txt
```

查询行格式：`E <src> <dst> <departure>` 或 `O <src> <dst> <lo> <hi>`；
网络格式 `TDR-TEXT-1` / `TDRBIN1` 见 `docs/PROTOCOL.md`。

C++ 与 C ABI 示例见 `docs/API.md`（`include/tdr/tdr.hpp`、
`include/tdr/tdr_c.h`，链接目标 `tdr_core`）。

## 验证结果（本机，Apple Silicon，单核口径）

`./build/tdr bench --full`（N=250000，M=700000，P=8,517,277 ≥ 800 万，
Q=4000：2577 精确 + 1423 区间最优；默认高频本地批次，网格 100 m/格、
半径 6 格）：

| 指标 | 结果 | 任务要求 |
|---|---|---|
| 4000 查询总耗时 `batch_ms` | **约 227–238 ms** | ≤ 520 ms |
| 峰值工作内存 `peak_rss_mib` | **约 404 MiB** | ≤ 450 MB |
| 全路径独立复核最坏链路误差 | **1.46e-11** | ≤ 1e-11 量级 |
| 与独立朴素参照（2577 精确查询）最大到达差 | **4.37e-11** | 严格一致 |
| A*（ALT+坐标）vs 纯 Dijkstra | 最大误差 **0**（同标号） | 一致 |
| CTest | **5497 checks，0 failures** | — |

基准还会输出 `naive_batch_ms`（独立的 O(K) 候选扫描 + 二叉堆常规参照）与
`speedup_vs_naive`。短途剖面下常规参照本身只探索很小区域，比值为 2–3×；
在折点密集/跨城高峰等更大搜索空间的剖面（`--radius 30 --local-frac 0.7`
等）下，包络预计算、radix heap、A* 剪枝与紧凑布局的优势显著放大。
性能随查询空间局部性与硬件变化；`batch_ms` 只计查询批，不含生成/
`finalize`/地标索引（分别约 0.4 s / 0.05 s / 0.7–1.0 s，单独报告）。

> 说明：区间最优在小图（n≤64）或 `use_pl_solver=true` 时使用精确 PL
> 函数传播求解；大图默认使用“多种子策略迭代 + 固定路径精确 PL 优化”的
> 快速路径，并已在中等随机图上与完整 PL 求解器对拍一致。所有返回路径
> 均由精确标量引擎生成并可逐步重放。

## 仓库结构

```
include/tdr/tdr.hpp      # C++ API、数据模型、Router/Network
include/tdr/tdr_c.h      # 稳定 C ABI
src/network.cpp          # 校验、PL 包络、文本/二进制读写、派生索引
src/router.cpp           # radix heap、ALT/坐标 A*、路径重建、复核、窗口求解
src/bench.cpp            # 城市规模生成器、朴素参照、基准报告
src/c_api.cpp            # C ABI 实现
src/cli.cpp              # tdr 可执行文件
tests/test_core.cpp      # 5497 项断言（含穷举路径/PL 差分预言机）
docs/                    # TASK/PROTOCOL/API 文档
```
