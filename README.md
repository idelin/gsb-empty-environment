# polytope_intersection

纯标准库 C++20 三维半空间交集引擎。输入任意数量的闭半空间

```text
nx * x + ny * y + nz * z <= offset
```

输出空集、无界集、零体积退化集（点、线段、平面多边形）或有界三维凸多面体，
并有界实体给出无重复顶点、闭合半边拓扑、外法向一致的凸面片和体积。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

工程零外部依赖，库目标为 `polytope::intersection`。

## C++ API

```cpp
#include "convex_intersection.hpp"

#include <vector>

std::vector<polytope::Halfspace> hs = {
    {{ 1, 0, 0}, 1}, {{-1, 0, 0}, 1},
    {{ 0, 1, 0}, 1}, {{ 0,-1, 0}, 1},
    {{ 0, 0, 1}, 1}, {{ 0, 0,-1}, 1},
};

polytope::Options options;
options.epsilon = 1e-13;      // 单位法向下的几何容差
options.canonicalize = true;  // 默认确定性顶点/面顺序

polytope::Result r = polytope::intersect(hs, options);
// r.status == polytope::Status::Ok
// r.volume == 8
// r.mesh.vertices / edges / faces
```

也可使用连续数组重载：

```cpp
polytope::Result r =
    polytope::intersect(normals_xyz, offsets, count, options);
```

`normals_xyz` 为 `3 * count` 个交错存放的法向分量。

### 状态

| `Status` | 含义 |
|---|---|
| `Ok` | 有界、满三维、正体积实体 |
| `Empty` | 交集为空 |
| `Unbounded` | 交集无界（含无界的低维集） |
| `DegeneratePoint` | 单点 |
| `DegenerateSegment` | 有界线段 |
| `DegeneratePolygon` | 有界平面凸多边形 |
| `InvalidZeroNormal` | 存在零法向 |
| `InvalidNonFinite` | 法向或偏置含 NaN/Inf |
| `InvalidArgument` | 空指针等调用参数错误 |
| `NumericalFailure` | 无法完成数值计算 |

几何状态与错误状态分离；错误状态的 `Result::is_error()` 为真。

### 拓扑约定

- `Face::vertices` 从外侧沿 `Face::normal` 看为逆时针。
- `Face::normal` 为单位外法向，`Face::offset` 满足
  `normal . x <= offset`。
- 三维实体的每条边恰有两个相邻面，满足 `V - E + F = 2`。
- 顶点和边均已去重；共面三角形已合并为单个凸多边形面。
- 点集没有边和面；线段有一个边、无面；平面多边形有一个有序面。
- 三维实体的 `volume` 由局部坐标中的散度定理计算，并做刚体平移消减。

## 算法

1. 输入校验、单位法向化、精确重复/同向嵌套半空间归并。
2. 低维两阶段单纯形做可行性判定和严格内点/内切球判定；约束行按量级
   正比例缩放，避免跨尺度相位 I 失衡。
3. 无界判定使用回收锥方向 LP；有界满维体先平移到局部坐标。
4. 局部对偶 `q_i = n_i / (b_i - n_i . x0)` 构造凸包，邻接面直接映射为
   原多面体顶点和棱；凸包顶点映射为原多面体面片。该步避免逐面裁剪的
   `O(n * faces)` 累积。
5. 凸包使用带冲突图的增量 QuickHull；有冲突面维护就绪队列，复杂度和
   实际运行均保持近线性/近 `n log n`。
6. 退化集按多个 LP 极值方向求仿射包，再降维到 2D/1D 精确构造。
7. 平移敏感的点积与偏置消减使用标准库实现的 double-double 误差补偿。

## CLI

```sh
./build/polytope_cli --input model.txt --json
```

文本格式：第一行为半空间数，随后每行四个数 `nx ny nz offset`。读 stdin 时
省略 `--input`。

## 验证与基准

测试覆盖盒体、四面体、八面体、旋转盒体、5 万重复/反向贴合平面、
数十平面共点、近平行小角度、1e8 尺度平移、空集、无界、点/线/面和非法输入。

本机 Apple Clang Release、单核结果：

| 用例 | 本实现 | 朴素逐面裁剪 | 加速 |
|---|---:|---:|---:|
| 5000 个全激活球面切平面 | 0.0208 s | 1.915 s | 92x |
| 50000 个全激活球面切平面 | 0.62 s | 未在合理时间完成 | >45x |
| 50000 条含大量冗余的半空间 | 0.029 s | - | - |

5 万全激活用例输出 `99996` 个顶点、`149994` 条边、`50000` 个面，
峰值常驻内存约 `111 MiB`。法向/偏置基准测试与精确构造参照的体积相对误差
目标为 `< 1e-12`，退化拓扑由闭合性、Euler 特征和面片法向检查覆盖。

复现：

```sh
./build/polytope_tests
./build/polytope_bench 50000 1 sphere
./build/polytope_naive_bench 5000 1
```
