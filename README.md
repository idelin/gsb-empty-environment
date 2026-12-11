# planar_core

纯标准库 C++20 的无向图平面性判定、组合嵌入与 Kuratowski 反例核心库。
库不依赖第三方代码，输入允许非连通分量、孤立点、自环、重边、割点和桥。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Release 构建默认启用 `-O3 -DNDEBUG`。产生：

- `libplanar_core.a`：核心静态库。
- `planarity_cli`：可脚本核验的命令行工具。
- `planarity_selftest`：基础自测。

## 库接口

```cpp
#include "planar/planarity.hpp"

std::vector<planar::InputEdge> edges = {{0, 1}, {1, 2}, {2, 0}};
planar::Result r = planar::analyze(3, edges);

if (r.planar) {
    // r.embedding: 旋转系统、面环 CSR、对偶边
} else {
    // r.certificate: K5 / K3,3 细分证书
}
```

主要入口：

- `planar::analyze(n, edges, build_certificate = true)`：完整判定与证书。
- `planar::is_planar(n, edges)`：只做判定，适合大规模快速筛选。

`InputEdge::u` 和 `InputEdge::v` 使用 `[0, n)` 的顶点编号。边编号就是输入
下标 `e`，对应的两条有向半边（dart）为：

- `2*e`：`u -> v`
- `2*e+1`：`v -> u`

核心数据结构：

- `PlanarEmbedding::rotation_next[d]`：在 `tail(d)` 处的顺时针下一个 dart。
- `PlanarEmbedding::rotation_first[v]`：顶点 `v` 的任一入射 dart。
- `face_ring_begin`、`ring_dart_begin`、`ring_darts`：面与面环的 CSR。
- `ring_isolated_vertex[r]`：孤立点环对应的顶点；普通环为 `kInvalidVertex`。
- `edge_face_left[e]`、`edge_face_right[e]`：每条原始边的两个关联面。

面 `0` 是全局外表面。非连通图的外表面包含每个连通分量的一条边界环，因此
一个面可以由多条环组成。这满足

```text
V - E + F = 1 + C
```

其中 `C` 为连通分量数。桥的两个关联面相同；自环和重边会生成相应的退化面。

## CLI

```sh
./build/planarity_cli [--one-based] [--decision] [--no-certificate] [--stats] [input]
```

不指定 `input` 时从标准输入读取。默认顶点编号从 0 开始；
`--one-based` 将输入编号解释为从 1 开始。`--decision` 只输出
`PLANAR` 或 `NONPLANAR`。`--stats` 将单次分析耗时和进程峰值 RSS 写到
标准错误，不污染结果流。

输入：

```text
n m
u0 v0
...
u(m-1) v(m-1)
```

### 平面输出

```text
PLANAR 1
N <n>
M <m>
C <components>
ROTATION
<v> <degree> <clockwise-darts...>
FACES <face-count>
FACE <f> <ring-count>
RING <dart-count> <isolated-vertex|-1> <darts...>
DUAL <m>
<edge-id> <left-face> <right-face>
```

`ROTATION` 每行给出一个顶点的顺时针 dart 循环。自环会在同一个顶点出现
两次。面环中的 dart 首尾相接，最后一条 dart 的 head 等于第一条 dart 的
tail。孤立点使用零 dart 环，并在 `RING` 的第二个字段给出顶点编号。

### 非平面输出

```text
NONPLANAR 1
N <n>
M <m>
CERTIFICATE 1
TYPE K5
COREVERT <count> <vertices...>
PART <count> <vertices...>
PART <count> <vertices...>
COREEDGE <a> <b> <edge-count> <original-edge-ids...>
...
CERTEDGES <count> <original-edge-ids...>
```

`TYPE` 为 `K5` 或 `K3,3`。`COREEDGE` 给出核心边对应的原始边集合，
这些边首尾连接后可收缩为一条 `a-b` 路径；集合内部顺序不参与语义。
`CERTEDGES` 是全部路径边的排序去重并集，即最终可独立核验的
极小不可平面子图边集。对 `K3,3`，两个 `PART` 行正好给出 3+3 二分划。
若使用 `--no-certificate`，非平面时只输出 `CERTIFICATE 0`。

## 算法

1. 去重非环边，忽略不影响平面性的自环和重边，构造简单图。
2. 对每个连通分量做迭代式 DFS，运行线性时间 Left-Right 平面性判定。
3. 由 LR 分区符号构造组合嵌入，再插回重边和自环。
4. 用 `next(twin(d))` 枚举面环，映射到全局外表面并生成对偶边。
5. 非平面时收缩度数 2 的路径，使用 QuickXplain 条件递归删边定位
   K5/K3,3 细分，再展开为原始边集。

LR 判定与嵌入为 `O(V + E)` 时间（除每个顶点邻接排序外；实际使用整数
层级排序）。内存为 `O(V + E)`。

## 压测结果

在本机 Apple arm64、Release `-O3 -DNDEBUG`、单线程条件下：

- 50 万顶点、1,499,994 条边的平面极大三角剖分：
  - `--decision`：约 0.2 秒。
  - 完整旋转/面环/对偶输出：约 2--3 秒（输出文件约 101 MiB）。
  - 峰值 RSS：约 293 MiB。
- 10 万顶点、299,995 条边：判定约 0.05 秒。

大规模路径退化图的反例可能包含大量原始边，此时输出大小本身为
`Theta(E)`；普通 K5/K3,3 和短细分反例可在毫秒级完成。

## 随机对拍

仓库附带两个不参与库构建的开发期对拍脚本：

```sh
node tools/fuzz_rotation.js ./build/planarity_cli 1000
node tools/fuzz_output.js ./build/planarity_cli 1000
```

- `fuzz_rotation.js` 对小图枚举所有顶点旋转系统，独立判定平面性。
- `fuzz_output.js` 校验旋转系统、面环闭合、Euler 计数、对偶面一致性，
  以及非平面证书的 K5/K3,3 结构和边集合法性。
