# GSB 二维可见性计算模块

面向室内无人车激光雷达盲区评估与大型厂房安防覆盖分析的无第三方依赖 C++17 模块。
支持“1 条外边界环 + 多个任意非凸孔洞环”的双精度多边形场景，提供：

- 视点完整可见性多边形、严格简单闭合拓扑检查与补偿面积计算；
- 共线顶点、视点落在边/顶点、微米级窄缝、掠射和重合边界等退化构型处理；
- 非法环、自交环、零面积环、非有限坐标、视点在外部或孔洞内部的明确错误；
- BVH 空间索引、角度键基数排序、相干角扫描和批量互视查询；
- 严格闭线段策略与“允许边界接触但不进入障碍内部”策略；
- 单元/差分测试、ASan/UBSan 验证和 40k 边规模基准。

## 目录

- `include/gsb/visibility.h`：嵌入式公共 API。
- `src/geometry.hpp`：双精度快速谓词、二进制 `double` 精确符号回退、线段关系。
- `src/index.hpp`：BVH、射线最近查询、线段候选遍历和自适应交点容差。
- `src/visibility.cpp`：场景规范化/校验、点定位、角排序、间隙包络、多边形清洗、面积和互视。
- `tests/test_visibility.cpp`：已知面积、拓扑、非法输入、300 组暴力互视对照、24 组随机场景×5 视点的独立 Oracle 面积差分、共线/微米狭缝测试。
- `benchmarks/scale_scene.hpp`：确定性的 40,000 边、600 孔洞、2,000 视点、100,000 对生成器。
- `benchmarks/bench_scene.cpp`：规模、耗时、失败数、面积校验和与 RSS 基准。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/gsb_bench
```

只构建库和测试时可关闭基准：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DGSB_BUILD_BENCHMARKS=OFF
```

直接编译测试：

```sh
clang++ -std=c++17 -O2 -Iinclude tests/test_visibility.cpp src/visibility.cpp -o gsb_tests
./gsb_tests
```

## API 示例

```cpp
#include "gsb/visibility.h"

gsb::Scene scene;
scene.outer = {{-100.0, -100.0}, {100.0, -100.0},
               {100.0, 100.0}, {-100.0, 100.0}};
scene.holes.push_back({{10.0, -5.0}, {20.0, -5.0},
                       {20.0, 5.0}, {10.0, 5.0}});

gsb::VisibilityEngine engine(std::move(scene));
if (!engine.valid()) {
  // engine.error() 给出第一个结构/输入错误。
}

gsb::VisibilityResult view = engine.visibility({0.0, 0.0});
if (view.ok()) {
  // view.polygon 是逆时针、去重并去除共线细分点后的简单闭合多边形；
  // view.area 是平移原点后的 Kahan/Neumaier 补偿 shoelace 面积。
}

const bool visible = engine.visible(
    {0.0, 0.0}, {15.0, 0.0},
    gsb::PairPolicy::ClosedBoundaryIntersectionBlocks);

std::vector<gsb::PairQuery> pairs;
std::vector<std::uint8_t> flags = engine.batch_visible(pairs);
```

`VisibilityOptions::pair_policy` 默认为
`ClosedBoundaryIntersectionBlocks`，与题面“严格闭线段无穿透”一致：端点接触、
顶点擦碰、共线重叠或正常穿越边界都会判定为遮挡。若业务定义允许沿墙/擦顶点
但不进入障碍内部，可显式使用 `InteriorPenetrationBlocks`；该模式会收集交点
参数并检查相邻区间中点所在的环域。

## 正确性设计

- 外环绕向规范化为 CCW，孔洞规范化为 CW；点定位使用带半开顶点规则的绕数和
  空间候选查询。
- 场景构建时用 BVH 候选检查环自交、相邻边回退重叠和不同环相交；非有限坐标
  在规范化前拒绝。
- 每个视点收集全部顶点方向，先用无三角函数的单调 32 位角度键做基数排序，
  再用精确/自适应方向比较做一次插入求精，保证极端共线顺序稳定。
- 角隙探针使用正向量和保持在角锥内；扫描时只更新当前遮挡边和事件顶点邻边，
  遮挡链切换时回退到 BVH 最近射线查询。
- 输出序列按极角递增组织；相邻间隙在同一射线上的两个不同交点自然形成可视
  性边界中的切向桥，重复点和共线细分点在不改变几何面积的前提下清理。
- 面积计算将多边形平移到首顶点以减少坐标原点远时的抵消，并使用补偿求和。
- 测试中的独立 Oracle 使用 `std::sort` 全方向排序和逐间隙全 BVH 射线求值，
  与主实现的基数排序/相干扫描路径相互独立。

## 规模基准

`gsb_bench` 默认生成题设规模：外边界 2,000 条带微扰动边，600 个径向非凸
孔洞共 38,000 条边，总计 40,000 条边；2,000 个视点中包含随机自由点和
32 个外/孔洞顶点边界点；100,000 对随机视点查询。程序输出各阶段毫秒数、
平均输出顶点数、失败数、校验和、RSS 和库自身估算内存。

在当前开发机（Apple Silicon、单进程、Release）上，最终代码的测试与
ASan/UBSan 均通过；规模生成场景连续运行 `failed=0`，进程 RSS 约 30 MiB，
远低于 240 MiB 上限。批量严格互视经线段-AABB 遍历优化后约为 0.08–0.13 s
/100,000 对（机器负载和编译参数会造成波动）。可见性阶段仍按每个视点处理
40k 个角事件，当前自研实现的本地端到端耗时尚未达到题设 620 ms 目标；
该基准主要用于回归和热点定位，后续可在保持同一 API 的前提下接入三角扩展/
可见性复杂数据结构或进一步降低角扫描常数。

## 线程与嵌入说明

引擎构建后只读，可被一个宿主线程顺序调用；当前版本不保证同一
`VisibilityEngine` 实例上的并发调用。需要并行批处理时，可为每个工作线程
创建独立 `VisibilityEngine`（场景数据可由宿主共享只读 `Scene` 后分别构造）。
库只使用 C++17 标准库和本机编译器，不依赖 CGAL、Boost、网络或 GPU。
