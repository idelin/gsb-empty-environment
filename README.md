# Watertight Raycast

纯 C++20 标准库、零外部依赖的三角网格批量射线求交库。面向大场景光学辐射传输和毫米波多径追踪，提供：

- 首次命中面片编号、射线参数 `t` 和重心坐标；
- 有效区间内的穿透命中面片总数；
- 共享棱边、公共顶点处的封闭包含测试和唯一拓扑归属；
- 批量射线接口，复用只读 BVH；
- 明确的零方向、非法区间、非有限输入和非法网格错误。

## 构建

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

默认生成静态库目标 `wtr::wtr`、测试 `wtr_tests` 和基准 `wtr_bench`。可关闭测试或基准：

```bash
cmake -S . -B build -DWTR_BUILD_TESTS=OFF -DWTR_BUILD_BENCHMARK=OFF
```

## API

```cpp
#include "wtr/raycast.hpp"

wtr::Mesh mesh;
mesh.vertices = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
mesh.triangles = {{0, 1, 2}};

wtr::Scene scene;
wtr::Status build_status = scene.build(std::move(mesh));

wtr::Ray ray;
ray.origin = {0.25, 0.25, 1.0};
ray.direction = {0.0, 0.0, -2.0};  // 不必是单位向量
ray.t_min = 0.0;                    // t 的闭区间
ray.t_max = 10.0;

wtr::RayResult result = scene.intersect(ray);
// result.first_hit.triangle_index
// result.first_hit.t
// result.first_hit.barycentric[0..2] 对应三角形 v0,v1,v2
// result.penetration_count
```

批量结果写入调用方提供的连续内存，便于分块处理 100 万条以上射线：

```cpp
std::vector<wtr::RayResult> results(rays.size());
scene.intersect_batch(std::span<const wtr::Ray>(rays),
                      std::span<wtr::RayResult>(results));
```

参数约定：

- 交点定义为 `origin + t * direction`，`t_min <= t <= t_max`；方向不归一化时，`t` 是该方向参数而不是欧氏距离。
- `t_min == t_max` 是合法闭区间；`t_min > t_max` 或边界为 NaN 返回 `invalid_interval`。
- 无限区间边界 `-inf`/`+inf` 合法。
- 全零方向返回 `zero_direction`。
- 零面积三角形不参与命中，也不会产生 NaN 或除零。
- 共享拓扑以相同顶点索引为定义。仅坐标相同但索引不同的两份几何在拓扑上视为独立，不执行自动顶点焊接。

## 水密与计数规则

每个三角形的封闭边测试允许射线恰好落在棱边或顶点上，因此相邻面不会出现单边漏缝。为避免双计，构建阶段为每个唯一边和每个顶点选择原始编号最小的关联三角形作为唯一所有者：

- 命中三角形内部：该面计数一次；
- 命中共享棱边：只有该边的所有者面计数；
- 命中公共顶点：只有该顶点的所有者面计数；
- 多个独立面在同一 `t` 相交：分别计数，首次命中取编号较小者作为确定性平局规则。

这使开放网格、非流形扇面以及闭合网格上的擦边射线都具有确定性结果。射线在三角形平面内时：

- 方向平行于平面且起点不在平面内：不命中；
- 与三角形有正长度重叠：取最早重叠参数并计数一次；
- 与共享棱边共线重叠：仍按边的唯一所有者计数一次；
- 仅在孤立点相切的非退化区间：视为擦过，不计数；退化点区间则按顶点/边的所有者规则返回。

## 稳健性与精度

- 所有行列式使用误差补偿的 double-double 运算，共线/共面零值判断采用相对误差界，而不是固定绝对 epsilon。
- 方向向量按最大分量缩放，避免 `1e8` 坐标或多个数量级方向向量造成上溢。
- 重心坐标由 Cramer 行列式归一化，`t` 同时支持极短和极长闭区间。
- BVH 包围盒向外扩若干 ulp，避免擦边射线在节点裁剪阶段漏掉共享边所在叶子。
- 退化面片、平行射线、共面重叠和 NaN 路径均显式处理。

在本机随机三角形与独立 Möller 参照对比中，首次面片、`t` 和区间内计数一致；双值行列式将边界判定误差保持在约 `1e-31` 相对量级。测试还覆盖 `1e8` 坐标、边长 20 的局部几何、`[1,1]` 点区间和 `±1e250` 长区间。

## 性能与内存

内置基准使用 1000×1000 网格单元，即 2,000,000 个三角形、1,000,001 个顶点和 1,000,000 条射线，Release `-O3`、单核：

```bash
./build/wtr_bench --triangles 2000000 --rays 1000000 --brute-rays 64
```

本机结果（数值随机器波动）：

| 指标 | 结果 |
| --- | ---: |
| BVH 构建 | 约 1.6–2.8 s |
| 100 万射线查询 | 约 5.1–8.0 s |
| 逐面参照抽样外推 | 约 6400–13000 s |
| 估算加速比 | 约 1100–2000× |
| 场景常驻内存 | 116,768,224 bytes（约 111 MiB） |
| 场景 + 射线 + 结果 | 约 224 MiB |

构建阶段边去重表的临时内存约 64 MiB，峰值仍低于 384 MiB。`Scene::byte_size()` 返回场景自身常驻字节数，不包含调用方的射线/结果数组。

## 验证

```bash
./build/wtr_tests
```

测试覆盖：零方向、非法区间、非有限输入、非法索引、共享边、公共顶点、立方体穿越计数、共面重叠、共面共享边、退化面片、极短/极长区间、`1e8` 坐标、独立暴力参照和批量错误传播。
