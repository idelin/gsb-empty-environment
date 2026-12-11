# GSB 高精度二维多边形最短路径库

纯 C++20 标准库实现，零第三方依赖，使用 CMake 构建。库接收一个外轮廓、若干孔洞多边形和批量起止点，输出每对查询的合法欧氏最短折线路径、总长度和明确状态码。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

本仓库在 Apple Clang 21 / macOS arm64 上使用 `-std=c++20 -O3` 验证。若系统的 `/usr/bin/ar` 是未配置 Command Line Tools 的 Xcode 占位程序，可在配置时显式指定：

```bash
cmake -S . -B build-release \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

构建目标：

- `gsb_path`：静态库 `gsb::path`，公开头文件 `include/gsb/path_planner.hpp`。
- `gsb_path_cli`：命令行批处理工具。
- `gsb_tests`：固定绕障、共线边、边界点、1e8 坐标跨度、单点相切孔洞和批量状态测试。
- `gsb_random_oracle`：40 组随机多孔洞域、1000 个查询，与独立全可见性图 Dijkstra oracle 比较长度。
- `gsb_bench`：朴素全可见性参照、加速比、误差、RSS 和 20 万线段/5 万查询规模压测。

## 输入格式

CLI 使用简单文本格式 `GSB-PATH-1`：

```text
GSB-PATH-1
OUTER 4
0 0
100 0
100 100
0 100
HOLES 1
HOLE 4
40 40
60 40
60 60
40 60
QUERIES 3
10 50 90 50
10 10 90 90
-1 50 90 50
```

坐标支持整数和十进制浮点、科学计数法。外轮廓和孔洞的顺/逆时针方向均可，内部会规范化面积方向。边界点、边界顶点和相切接触点属于合法闭域。

运行：

```bash
./build/gsb_path_cli solve examples/square_hole.gsb --format json
./build/gsb_path_cli solve examples/square_hole.gsb --format lines --output results.txt
```

JSON 输出包含 `index`、`status`、`status_name`、`length` 和 `path`。`lines` 格式输出每个结果的 `RESULT` 行和若干 `POINT` 行。

## C++ API

```cpp
#include "gsb/path_planner.hpp"

gsb::Domain domain;
domain.outer.vertices = {{0.0, 0.0}, {100.0, 0.0}, {100.0, 100.0}, {0.0, 100.0}};
gsb::Polygon hole;
hole.vertices = {{40, 40}, {60, 40}, {60, 60}, {40, 60}};
domain.holes.push_back(hole);

gsb::PlannerOptions options;
options.exact_vertex_limit = 1200; // 小规模域使用精确全可见性图
options.verify_path = true;

gsb::PathPlanner planner(domain, options);
auto result = planner.solve({10.0, 50.0}, {90.0, 50.0});

if (result.ok()) {
    for (auto [x, y] : result.points) { /* 拐点序列 */ }
    double length = result.length;
}
```

批量接口：

```cpp
std::vector<gsb::Query> queries = {
    {{10, 50}, {90, 50}},
    {{10, 10}, {90, 90}}
};
std::vector<gsb::PathResult> results = planner.solve_batch(queries);
```

状态码：

| 值 | 枚举 | 含义 |
|---:|---|---|
| 0 | `kOk` | 找到合法路径 |
| 1 | `kInvalidInput` | 多边形/查询坐标非法 |
| 2 | `kOutsideDomain` | 起点或终点位于外廓外或严格进入孔洞 |
| 3 | `kDisconnected` | 两点合法但属于不连通自由域分量 |
| 4 | `kInternalError` | 内部几何/剖分或校验失败，`PathResult::message` 给出原因 |

## 算法组成

- **几何内核**：二维方向、线段关系、点在多边形内、三角形包含和长度计算。整数坐标使用 `__int128` 精确方向判定；浮点坐标使用有界舍入/坐标量级容差，覆盖共线连续边、中点平均残差、切点和 1e8 跨度。
- **空间索引**：线段 BVH 支持包围盒候选查询、垂直桥接射线最近交点；三角形 BVH 支持批量查询点定位。
- **孔洞合并**：为每个孔洞选择顶部锚点，用垂直射线和 BVH 找最近边界；必要时在目标边插入分割点，再把孔洞环和双向桥接边拼成弱简单多边形。桥接仅用于剖分，之后将两条重合桥接边对应的三角形重新连接为内部门户。
- **三角剖分**：事件驱动耳切；耳三角形有效性由点 BVH 做活动顶点阻塞查询，阻塞者删除时唤醒等待候选，避免朴素 O(n²) 点包含扫描。
- **路径求解**：
  - 顶点数不超过 `exact_vertex_limit` 时，构建所有边界顶点的可见性图，使用 BVH 加速合法可见性判定，并对每对查询运行 Dijkstra；这是与独立 oracle 对拍的精确路径基线。
  - 大规模域使用三角形 BVH 定位、三角网格邻接 A*、有序门户和漏斗字符串拉紧，输出绕障碍拐点；随后执行逐段边界合法性校验。
- **内存控制**：不构建 O(n²) 全可见性图；主要存储为 O(n) 的边界、BVH、三角形和邻接表。基准中 204,173 条边界线段、3,000 个孔洞的进程峰值 RSS 约 200 MiB。

## 验证

`gsb_random_oracle` 使用独立实现的全边界扫描可见性图和 Dijkstra，在 40 个确定性随机多孔洞域上检查 1000 个合法查询；当前结果全部通过，最大长度误差远低于 `1e-11` 相对要求。`gsb_tests` 覆盖：

- 方形孔洞的上下绕障解析长度；
- 起点位于外边界和孔洞角点；
- 共线连续边与插入中点；
- `10^8` 坐标跨度和整数精确方向；
- 单点相切孔洞及切点查询；
- 域外、孔洞内和相同点状态；
- 批量结果与强制网格模式。

## 性能基准

`gsb_bench --quick` 在约 443 条边界线段上比较朴素全可见性图构建+查询与网格引擎；`gsb_bench --full` 生成约 204,173 条边界线段、3,000 个孔洞和 50,000 个查询。基准输出包含各阶段秒数、QPS、状态码、最大相对误差和 `ru_maxrss` 峰值。

> 注：小规模默认走精确可见性图；`--mesh` 可强制三角网格漏斗路径。大规模模式避免数十 GB 的全可见性图，但单查询 A* 走廊搜索仍可继续加入分层导航图/双向搜索以进一步提高 5 万查询吞吐。
