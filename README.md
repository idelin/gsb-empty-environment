地理空间数据库与嵌入式几何索引模块在应对高重叠度二维矩形数据时，经典 Guttman R-Tree 的简单面积最小化分裂会导致严重查询退化，而 Beckmann 等人提出的 R*-Tree 引入了重叠面积增量最小化选子树、拓扑周长最小化选分裂轴以及节点溢出时的强制重插（Forced Reinsert）机制。请用 C++17 实现可嵌入空间查询引擎的 R*-Tree 索引库（零外部库依赖，`-Wall -Wextra -Wconversion -Werror` 零告警）。核心实现须严格遵循 R*-Tree 论文算法：1）`ChooseSubtree`：当目标子节点为叶子层时按最小重叠增量（Overlap Enlargement）决策，并列时依次以面积增量与面积决胜；指向非叶子节点时按面积增量与面积决胜；2）`OverflowTreatment`：同一层级在单次插入过程中首次溢出时（根节点除外），不立即分裂而是按矩形中心到节点 MBR 中心的距离排序，将最远的 `p = floor(0.3 * M)` 个条目摘除并从根重新插入，二次溢出才执行分裂；3）`ChooseSplitAxis` 与 `ChooseSplitIndex`：分别按 X/Y 轴的下界与上界排序，以全部候选分割的周长之和（Margin）最小选轴，再以重叠面积最小（面积次之）选切点；4）实现矩形相交查询、完全包含查询、精确删除（下溢节点条目收集重插）以及基于最小堆 `MinDist` 的精确 K 近邻（k-NN）增量搜索。测试须以暴力线性扫描作为真值，验证删除重插、退化零面积点矩形、大量重叠区域及 k-NN 精确距离排序。

## Build

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The implementation is a header-only C++17 library in `include/rstar_tree.hpp`.
It has no third-party dependency. The test target is compiled with
`-Wall -Wextra -Wconversion -Werror`.

## Usage

```cpp
#include "rstar_tree.hpp"

rstar::RStarTree<int, int, 32> tree;
tree.insert(rstar::Rect<int>(0, 0, 10, 10), 42);

tree.queryIntersects(rstar::Rect<int>(1, 1, 5, 5), [](int id) {
    // Process intersecting entry.
});

tree.queryContained(rstar::Rect<int>(0, 0, 20, 20), [](int id) {
    // Process entry fully contained by the query rectangle.
});

const auto nearest = tree.nearest(rstar::Point<int>{20, 20}, 5);
tree.erase(rstar::Rect<int>(0, 0, 10, 10), 42);
```

The first template parameter is the coordinate type and the second is the
stored value type. The third parameter is the node capacity `M`.
