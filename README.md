# Voxel Topology（C++20 体素连通域与拓扑不变量库）

零外部依赖的 C++20 静态库，用于 3D 二值体素网格的确定性连通域提取，并逐组件输出：

- 体素数 `voxel_count`
- 三维闭区间包围盒 `bounding_box`
- 三阶 Betti 不变量：`beta0_connected_components`、`beta1_tunnels`、`beta2_cavities`
- 欧拉示性数 `euler_characteristic = beta0 - beta1 + beta2`

支持 `6` 邻接与 `26` 邻接，可处理空网格、全满网格、单层薄壁、多层嵌套壳体、互锁环链、随机多孔结构以及紧贴网格边界的实体。

## 数据约定

输入为连续的 `const std::uint8_t*` 数组，任意非零字节均视为前景。维度顺序为 `x` 最快、`y` 居中、`z` 最慢：

```text
index = ((z * dimensions.y) + y) * dimensions.x + x
```

组件按其第一个体素的线性下标升序编号，因此相同输入和相同邻接模式下输出顺序完全确定。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

构建产物包括：

- CMake 目标 `voxel_topology::voxel_topology`（静态库 `libvoxel_topology.a`）
- 测试 `test_voxel_topology`
- 512³ 基准 `benchmark_voxel_topology`
- 朴素 BFS 对照 `naive_cc_benchmark`
- 原始体素 CLI `voxel_topology_cli`

可通过 CMake 选项关闭附加目标：

```sh
cmake -S . -B build \
  -DVOXEL_TOPOLOGY_BUILD_TESTS=OFF \
  -DVOXEL_TOPOLOGY_BUILD_BENCHMARKS=OFF \
  -DVOXEL_TOPOLOGY_BUILD_CLI=OFF
```

## CMake 链接

在你的 `CMakeLists.txt` 中：

```cmake
add_subdirectory(path/to/voxel-topology)

add_executable(my_analysis main.cpp)
target_link_libraries(my_analysis PRIVATE voxel_topology::voxel_topology)
```

安装后也可直接链接已安装的 `voxel_topology` 静态库与 `include/` 头文件。

## C++ API

```cpp
#include "voxel_topology/voxel_topology.hpp"

using namespace voxel_topology;

Dimensions dims{512, 512, 512};
AnalysisResult result = analyze(
    voxels.data(), dims, Adjacency::Face6);  // 或 Adjacency::Corner26

for (const ComponentInfo& component : result.components) {
    std::cout << component.id
              << ' ' << component.voxel_count
              << " b1=" << component.beta1_tunnels
              << " b2=" << component.beta2_cavities
              << " chi=" << component.euler_characteristic
              << '\n';
}
```

`std::span<const std::uint8_t>` 和 `analyze(data, nx, ny, nz, adjacency)` 重载也可用。

当组件数量达到数百万时，建议使用流式回调，避免保存全部 `ComponentInfo`：

```cpp
AnalysisResult summary = analyze(
    voxels.data(), dims, Adjacency::Face6,
    [](const ComponentInfo& component) {
        // 立即写入文件、网络或自定义紧凑结构。
    });
```

## 命令行

CLI 读取无文件头的原始 `uint8` 体素，默认输出 JSONL；每行一个组件，最后一行为 summary：

```sh
./build/voxel_topology_cli \
  --input volume.raw \
  --nx 512 --ny 512 --nz 512 \
  --adj 6 \
  --format jsonl \
  --output components.jsonl
```

`--format text` 输出人类可读文本。`--output` 缺省时写入标准输出。

## 拓扑计算方法

每个前景体素被视为一个单位立方体，组件对应的立方体复形包含全部立方体及其唯一面、边、顶点。库不构造亿级显式单元集合，而是使用：

1. 带一位填充层的字节状态数组和有界 BFS/扫描行游程完成连通划分与包围盒统计。
2. 对每个格点的 `2×2×2` 体素占据模式使用 256 项整数权重表，直接累加精确欧拉示性数：
   `χ = V - E + F - C`。
3. 在组件包围盒的一层扩展域内，用 6 邻接扫描行游程洪泛计算补集连通区；不接触扩展盒边界的补集区即二维封闭空腔数 `beta2`。
4. 由欧拉关系得到隧道环数：
   `beta1 = beta0 + beta2 - χ`。

这与 26 前景邻接对应 6 背景邻接的数字拓扑对偶一致。选择 6 邻接时，仅面相邻前景进入同一组件；对角线或棱接触但未通过面路径连通的体素属于不同记录，各组件拓扑独立计算。选择 26 邻接时，棱/角接触属于同一组件的立方体复形。

所有计数均为整数运算，没有浮点拓扑判定，也没有外部拓扑库依赖。

## 验证

`tests/test_voxel_topology.cpp` 内置独立参照：显式构造每个组件的立方体单元集合计算 `V/E/F/C`，并用填充域补集 BFS 计算空腔，再逐项比较：

- 全部 `2×2×2` 的 256 种二值图案，分别使用 6/26 邻接；
- 全部 `2×2×3` 的 4096 种图案，分别使用 6/26 邻接；
- 多组确定性随机 `3³`、`4³`、`5×4×3`、`6×3×3` 图案；
- 空网格、全满网格、5³ 单层薄壁壳、9³ 双层嵌套壳、7×7×1 方形环和垂直互锁环链。

当前环境中 `ctest` 全部通过。

## 规模与内存

核心状态数组按填充网格分配，每体素 1 字节；512³ 原始输入为 128 MiB，填充状态约 129.5 MiB。遍历队列/游程队列只保留当前前沿，不保存完整标签图或显式立方体单元。

在 Apple Silicon、Release `-O3`、单线程环境下的本机抽样结果（机器相关，仅作量级参考）：

| 场景 | 邻接 | 分析耗时 | 进程峰值 RSS |
| --- | ---: | ---: | ---: |
| 512³ 全满实心网格（快速路径） | 26 | 约 0.03 s | 约 129 MiB |
| 512³ 单层立方薄壁壳，1,566,728 前景 | 6 | 约 0.91 s | 约 259 MiB |
| 512³ 六层嵌套壳，6 个组件 | 6 | 约 4.3 s | 约 259 MiB |
| 512³ 密度 0.1 随机体素，9,441,470 个组件（流式回调） | 6 | 约 4.3 s | 约 259 MiB |

使用返回 `std::vector<ComponentInfo>` 的 API 时，结果数组内存随组件数增长；超大量小组件应使用流式回调或 CLI。

## 基准程序

```sh
./build/benchmark_voxel_topology --n 512 --shape shell --adj 6 --show 1
./build/benchmark_voxel_topology --n 512 --shape full --adj 26
./build/benchmark_voxel_topology --n 512 --shape nested --shells 6 --adj 6
./build/benchmark_voxel_topology --n 512 --shape random --density 0.1 \
    --adj 6 --stream
```

`--shape` 支持 `full`、`shell`（默认）、`nested`、`random` 和 `checker`。默认不打印全部组件，可用 `--show N` 输出前 N 条。
