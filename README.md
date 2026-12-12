# planar

零第三方依赖的 C++20 平面几何/平面细分库。输入二维双精度直线与线段，
构造无自交的平面图拓扑（顶点、无向边、定向半边、面域环、面积），并支持
大量查询点的快速定位。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库目标为 `planar::planar`（静态库），公开头文件为
`#include <planar/planar.hpp>`。也提供 `#include <planar.hpp>` 兼容入口。
安装后可用 `find_package(planar CONFIG REQUIRED)` 和
`target_link_libraries(app PRIVATE planar::planar)`。

## 公开 API

```cpp
namespace planar {

struct Point2 { double x, y; };
struct Segment { Point2 a, b; };
struct Line    { Point2 p, q; };   // p != q，直线经过 p、q

struct Primitive {
    PrimitiveKind kind;            // segment 或 line
    Point2 a, b;
    static Primitive segment(Point2, Point2);
    static Primitive line(Point2, Point2);
};

Arrangement build(
    const std::vector<Primitive>& primitives,
    const BuildOptions& options = {});

Arrangement build(const std::vector<Segment>&, const std::vector<Line>&,
                  const BuildOptions& = {});

Solution solve(const std::vector<Primitive>& primitives,
               const std::vector<Point2>& query_points,
               const BuildOptions& = {});
}
```

`solve` 一次返回 `Solution { Arrangement arrangement; std::vector<QueryResult>
queries; }`。也可以先 `build`，之后重复调用 `arrangement.locate(point)`。

### 拓扑结果

- `vertices()`：合并后的唯一顶点，坐标为原始输入坐标系。
- `half_edges()`：每条无向边对应两条反向半边，包含 `twin/next/prev/origin/target/face`。
  面走在半边左侧，因此面外环逆时针、内孔环顺时针。
- `faces()`：每个有界面一个 `Face`；`rings[0]` 为外环，`inner_rings` 指向孔环。
  环内是有序半边索引，可直接生成闭合多边形。
- `Face::area`：在局部高精度坐标中计算的面域面积；有界面为有限值，
  无界面为 `inf`。带孔面的面积已扣除孔环。
- `unbounded_face()`：全局无界外侧面的编号。
- `euler_characteristic()`：返回 `V - E + F`；对 `C` 个连通分量应满足
  `V - E + F = C + 1`。

### 点定位

`QueryResult::location` 为：

- `inside`：严格位于某个有界面内；
- `edge`：位于某条边上，`left_face/right_face` 给出两侧面；
- `vertex`：位于顶点，`vertex` 给出顶点编号；
- `unbounded`：位于无界区域；`face` 仍是该区域对应面编号。

判定容差按输出坐标的 ULP 量级缩放，并在计算前把坐标平移到局部原点，
避免 10^6 量级平移导致的灾难性抵消。

## 无界直线

直线本身没有有限端点。为使输出保持可闭合的二维半边拓扑，实现会将所有
无限直线裁剪到自动包围盒：

1. 包围盒覆盖输入线段、直线定义点、传入查询点，以及直线两两交点；
2. 裁剪后的单元若接触包围盒边界，`Face::bounded` 为 `false`，表示该面在
   原平面中无界；
3. 包围盒外侧再作为一个全局 `outer` 面输出。

因此所有有界面及其面积是原直线排列中的精确有界面；无界面保留原排列中
的扇区划分，并用裁剪后有限环表达。若只输入线段，则不会添加裁剪盒。

## 稳健性与实现

- 坐标先转为局部坐标，再以 double-double（约 106 位有效位）表示；
  交点、方向判断和面积累加都在该表示下进行。
- 线段交点用 BVH 生成候选对，避免 10^4 量级的全对扫描。
- 重合共线段的端点统一并入顶点集合，原子边按键值去重；多线共点按
  几何距离合并，垂直线走同一套参数公式。
- 每个顶点按极角排序出边，`next` 取目标顶点处 twin 的逆时针前驱，
  从而保证所有半边环闭合且面行走在左侧。
- 每个连通分量恰有一个负向外环。负环按“最小包含的有界面”归入孔环，
  否则归入全局无界面；从而正确处理嵌套、孔和多连通分量。
- 点定位用按 y 分桶的边索引和向右水平射线；顶点、边、面三类判定分别
  使用局部 ULP 容差，并处理射线命中顶点的扇区归属。

输入校验会抛出 `GeometryError`：

- `non_finite_coordinate`：`NaN` 或 `±inf`；
- `degenerate_segment`：零长线段；
- `degenerate_line`：直线定义点重合。

## CLI

```sh
./build/planar_cli solve < input.txt
```

输入格式：

```text
N
S x1 y1 x2 y2
L x1 y1 x2 y2
...
Q
qx qy
...
```

输出为包含顶点、半边、面环、面积和查询归属的 JSON。压力测试：

```sh
./build/planar_cli --bench 10000 500000
```

在本机 Release 构建、单线程下，10,000 条随机短线段 + 500,000 次查询的
典型结果为：构建约 0.02–0.05 秒，查询约 0.5–0.9 秒（约 80–100 万 QPS），
峰值常驻内存约 22 MiB。实际数值取决于几何分布与交点数。
