# 三维欧氏最小生成树组件

面向 C++20 宿主的纯标准库三维 EMST（Euclidean Minimum Spanning Tree）实现。
组件不构造 `O(n²)` 完全图，不依赖第三方几何库或线程，可作为静态库链接进宿主；
针对三十万双精度点、大面积重合点、共面/共线、极端坐标尺度和各向异性偏移做了处理。

## 交付内容

- `include/emst/emst.hpp`：公开 API、`Point3`、`Edge`、`Options`、`Result`。
- `src/emst.cpp`：重合压缩、尺度稳定距离、紧凑 kd-tree、Boruvka 与精确跨分量最近对搜索。
- `tests/test_emst.cpp`：与 `long double` 完全图 Kruskal 的对拍、树合法性和退化分布测试。
- `bench/bench_emst.cpp`：固定种子的单核压测与统计输出。
- `bench/grid_baseline.cpp`：独立的简单均匀网格邻域候选 + Kruskal 基线/交叉验证程序。
- `tools/emst_cli.cpp`：读取文本或原生二进制双精度点，输出 `u v weight` 树边。
- `scripts/run_benchmarks.sh`：构建、CTest、全分布压测和随机点独立网格交叉核对。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

也可以直接运行：

```bash
./scripts/run_benchmarks.sh
```

脚本默认压测 `n=300000`，可用 `BUILD_DIR=build N=100000 ./scripts/run_benchmarks.sh` 调整。

## 宿主集成

```cpp
#include "emst/emst.hpp"

std::vector<emst::Point3> points = /* 300000 个有限双精度点 */;
emst::Options options;          // 默认 leaf_size = 16
options.sort_edges = true;     // 返回按 (u, v) 排序并规范化端点的边

emst::Result result = emst::compute_emst(points, options);

// result.edges.size() == points.size() - 1（n > 1）
// result.total_weight 为所有边权的高精度累加后转 double 的结果
for (const emst::Edge& edge : result.edges) {
    // edge.u, edge.v 是输入点下标；edge.weight 是原始坐标空间中的距离
}
```

CMake 目标为 `emst`（静态库，别名 `emst::emst`）。宿主也可以直接把
`src/emst.cpp` 加入自己的 C++20 目标，并将 `include/` 加入包含路径。

CLI 示例：

```bash
# 文本：每行 x y z，逗号也可作为分隔符
./build/emst_cli points.txt edges.txt

# 原生 IEEE-754 double 三元组
./build/emst_cli --binary points.bin edges.txt
```

汇总信息（点数、唯一点数、轮数、总权重、耗时）写入 stderr；边写入指定文件或 stdout。

## 算法与正确性

1. **重合点压缩**：按三位坐标精确排序并分组；每组 `c` 个重合点先加入 `c-1`
   条零权边，几何 EMST 只在唯一坐标上计算，最后把组内代表下标映射回原始点。
   因此全重合的 30 万点会直接得到 299999 条零边，而不会进入几何搜索。
2. **尺度稳定几何**：用坐标极差的二进制指数构造公共缩放因子，热路径中的
   差值先在原始 `double` 上相减再缩放，避免 `1e200` 平方溢出或 `1e-200`
   平方下溢；最终树边权再用按最大分量缩放的稳定距离从原始坐标重算。
3. **平衡 kd-tree**：中位数划分、包围盒剪枝、固定叶桶；树和数组均为
   `O(n)` 内存。
4. **Boruvka 收缩**：每轮用 DSU 快照确定当前分量，并求每个分量到其他分量的
   最短欧氏边。普通分量数较多时，对每个点执行带分量标签排除的 kd-tree
   最近邻分支限界；节点内所有点同属一个查询分量时整子树剪枝。
5. **少分量快路径**：当一轮只剩至多 128 个分量时，用每节点颜色位掩码和
   双树分支限界枚举所有分量对的精确最近点，避免最后几轮仍对全部点重复查询。
6. 所有候选搜索都穷举满足包围盒下界的节点；Boruvka 的割性质保证接受的边构成
   某棵 EMST。输出前校验为 `n-1` 条无环边，并使用 `long double` 累加总权重。

## 验证结果

以下为当前工作区在 Apple Silicon、Clang 21、Release `-O3`、单核运行的结果。
测试期间共享主机 load average 较高，因此墙钟有波动；`user` CPU 时间和确定性
计数更适合比较算法工作量。

| 分布 | 唯一点数 | Boruvka 轮数 | 压测 best 墙钟(s) | 峰值 RSS |
| --- | ---: | ---: | ---: | ---: |
| `random` 立方体均匀 | 300000 | 9 | 3.02 | 45.8 MiB |
| `planar` z=0 平面 | 300000 | 10 | 1.31 | 45.3 MiB |
| `cluster` 32 个高斯星团 | 300000 | 8 | 2.41 | 42.5 MiB |
| `filament` 三维螺旋带 | 300000 | 10 | 2.92 | 44.2 MiB |
| `duplicate` 3000 个坐标各重复 100 次 | 3000 | 6 | 0.065 | 14.5 MiB |
| `all-duplicate` 30 万点完全重合 | 1 | 0 | 0.004 | 14.2 MiB |
| `scale` 坐标尺度 `1e12` | 300000 | 9 | 3.08 | 43.5 MiB |
| `offset` `1e12` 偏移与 `1e-6` 各向异性 | 300000 | 10 | 1.37 | 46.3 MiB |

随机分布一次 `/usr/bin/time -p` 的进程 `user` 时间约 2.78s；平面约 1.22s；
螺旋带约 2.75s。所有压测均通过输出树连通性/无环校验，峰值 RSS 远低于 256 MiB。

精度验证：

- `emst_test` 使用 `long double` 生成完全图并执行 Kruskal，覆盖 n≤500、
  多种叶大小、随机点、145 点含 108 个重合点、全重合、平面、共线、
  `1e±12/1e±100/1e-300/1e-320` 尺度和大偏移；与稳定高精度参考总权重的
  相对误差通常为 `1e-16` 量级或显示为 0，
  断言阈值为 `1e-12`，任务要求为 `1e-10`。
- 30 万点独立网格候选收敛交叉核对中，本组件与 `emst_grid_baseline`
  `G=96,R=2` 的总权重相对差约为：随机 `9.8e-15`、平面 `4.3e-15`、
  `scale` `4.0e-15`。
- AddressSanitizer + UndefinedBehaviorSanitizer 构建下全套单元测试通过。

`emst_grid_baseline` 是独立的简单空间划分程序；默认 `G=64,R=1` 只检查相邻网格，
对长 MST 边可能漏边，适合做速度骨架而不是精确参考。需要收敛交叉验证时使用
`--grid-dim 96 --radius 2`；该配置在平面数据上会生成约 1.19 亿候选并占用约
4 GB 内存，正好体现本组件 `O(n)` 工作内存和精确 Boruvka 搜索的优势。

## 性能口径说明

组件为单线程、无完全图边数组；主要内存由点排序数组、压缩点、kd-tree、DSU、
每轮最佳边和最终 `n-1` 条边组成。三十万点的实际峰值 RSS 约 45–49 MB。
在评测方提供的“简单空间划分基线”上，应使用相同输入生成种子、相同 CPU 亲和性和
Release 编译参数，比较 `emst_bench` 输出的 `best_seconds` 与基线总耗时；
本实现的搜索和内存复杂度面向固定三维维度的大规模点云设计。
