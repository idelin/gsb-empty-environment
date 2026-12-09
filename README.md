# 球面大圆弧多边形几何内核

可直接嵌入 C++17 宿主的单位球面大圆弧多边形模块。它不展开经度，也不依赖单一平面投影，因此在跨本初子午线、国际日期变更线、极点和大于半球的区域上保持同一套拓扑语义。

## 构建与接入

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

链接目标为 `SphericalGeometry::spherical_geometry`，公开头文件为
`include/spherical_geometry/spherical_polygon.hpp`。

```cpp
#include "spherical_geometry/spherical_polygon.hpp"

spherical::Polygon polygon = spherical::makePolygon(
    {{170.0, -20.0}, {-170.0, -20.0}, {-170.0, 20.0}, {170.0, 20.0}});

const auto area = spherical::polygonArea(polygon);
const auto overlap = spherical::intersect(polygon, other_polygon);
```

批量调用时先构造一次 `PreparedPolygon`，再复用其结果：

```cpp
spherical::PreparedPolygon a(polygon_a);
spherical::PreparedPolygon b(polygon_b);
const auto overlap = spherical::intersect(a, b);
```

## 数据语义

- 顶点是单位球面上的方向向量；允许微小舍入，明显非单位向量返回
  `Status::non_unit_direction`，不会静默缩放。
- 外环按逆时针定向时，多边形内部位于有向弧左侧。该约定允许外环覆盖超过
  一个半球；孔洞会自动规范为顺时针，因此面积按“外环左侧区域减去孔洞”计算。
- 相邻顶点严格对跖、零长度弧、少于三个不同顶点的环、自交或共线回折环均返回
  明确错误；空多边形返回 `Status::empty` 和零面积。
- 交集结果全部是闭合环：首尾顶点逐坐标相同。`is_hole`、`depth`、`parent`
  给出多分量与孔洞嵌套关系，`signed_area` 已按外环/孔洞角色带符号，求和即为
  `IntersectionResult::area`。
- 无交集返回 `Status::ok`、空 `rings` 和零面积；非法输入不返回部分结果。

## 实现要点

- 球面面积使用稳定的球面三角形有向超额公式；大于半球的区域通过有向环的左侧
  区域恢复，不把面积强制折回小半球。
- 交集边界来自两条输入边界的球面弧分裂、左右侧采样和方向一致的边界重接。
  共享顶点、严格共线重叠、切点和多连通分量在分裂阶段统一处理。
- 点在球面环内判定采用立体投影后的有向绕数，避免日界线和极点分支；
  嵌套关系另用外部参考点区分大区域与小孔洞侧。
- 自交检查、弧求交和大约束批处理均使用球面弧的保守三维包围盒 BVH。
- 所有工作缓冲按单对输入复用，不建立全局缓存；没有静态可变状态，可并发调用
  不同 `PreparedPolygon` 对。

## 验证与实测

`tests/spherical_geometry_tests.cpp` 覆盖半球精确面积、极冠、跨日界线环、孔洞、
大于半球外环、共享边/共享顶点、约 `1e-13` 球面度的微小重叠、多分量、孔洞嵌套、
非单位向量、对跖弧、自交环、空集和无交集。

可选的批处理基准：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DSPHERICAL_GEOMETRY_BUILD_BENCHMARK=ON
cmake --build build -j
./build/spherical_geometry_benchmark 8000 4
```

本机 Release 单核实测（Apple M1 Max）：

- 8000 对 4 顶点局部重叠多边形：约 0.06--0.08 秒，峰值 RSS 约 5 MiB。
- 8000 对 68/4 顶点、含 16 个孔洞的退化压力样本：约 0.33--0.36 秒，
  峰值 RSS 约 20 MiB。
- 单对 60000/60000 顶点相邻极冠：约 0.14 秒。
- 8000 对 148/4 顶点压力样本：约 0.9 秒，峰值 RSS 约 44 MiB。

极薄或大规模输入的绝对耗时取决于实际交点数、孔洞数和输出环长度；模块不会
预分配与总顶点数成正比的全局结构。
