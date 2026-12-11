# freesurface

纯标准库 C++20 有理双参数样条曲面求交库。支持最高双七次 NURBS 曲面、
一般非均匀节点向量和严格正权重，输出三维交线采样及两张曲面参数域中的
对应轨迹，并给出开放边界分支、内部闭环、边界重合段和奇异接触点的拓扑
报告。无第三方依赖。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

若系统同时存在多个工具链，可显式指定 `CMAKE_CXX_COMPILER`。测试程序也
可以直接构建：

```bash
c++ -std=c++20 -O2 -Iinclude tests/test_intersection.cpp \
    src/surface.cpp src/intersect.cpp -o freesurface_tests
./freesurface_tests
```

## API

公开头文件为 `include/freesurface/intersection.hpp`。

```cpp
#include "freesurface/intersection.hpp"

using namespace freesurface;

NurbsSurface a(1, 1,
               {0, 0, 1, 1}, {0, 0, 1, 1},
               {{0,0,0}, {0,1,0}, {1,0,0}, {1,1,0}},
               {1, 1, 1, 1});

NurbsSurface b(1, 1,
               {0, 0, 1, 1}, {0, 0, 1, 1},
               {{0.5,0,0}, {0.5,0,1}, {0.5,1,0}, {0.5,1,1}},
               {1, 1, 1, 1});

IntersectionOptions options;
options.geometryTolerance = 1e-11;

IntersectionResult result = intersect(a, b, options);
if (!result.ok) {
    // result.error 给出非法节点序、非正权重、维度失配或非法容差等原因。
    return 1;
}

for (const IntersectionBranch& branch : result.branches) {
    for (const IntersectionPoint& point : branch.points) {
        // point.point      : 三维交线采样
        // point.uvA/uvB    : 在曲面 A/B 参数域中的对应参数
        // point.residual   : 两参数点处曲面距离
    }
}
```

控制点和权重均按 `u` 主序存放：

```text
index(i, j) = i * countV() + j
```

其中 `countU = knotsU.size() - degreeU - 1`，`countV` 同理。构造函数不抛
异常；`validate()` 返回错误文本，`intersect()` 通过
`IntersectionResult::ok == false` 和 `error` 报错。需要异常风格的调用方可
使用 `validateOrThrow()`。

### 输出语义

- `BranchKind::OpenBoundary`：开放交线，`startBoundary`/`endBoundary`
  用位掩码说明端点落在哪张曲面的哪条参数边界。
- `BranchKind::ClosedInterior`：参数域内部闭环，`closed == true`，样本序列
  不重复首点。
- `BranchKind::BoundaryOverlap`：两张曲面边界曲线重合形成的交线段。
- `BranchKind::SingularContact`：单点相切或孤立奇异接触；同时收录在
  `singularContacts`。分叉交点在 `singularContacts` 中报告，交线分支本身
  保持可跟踪的开放/闭环段。
- `TopologyReport` 给出各类分支数、端点数、采样点数、最大残差、是否完整
  以及未完成原因。

每个输出参数对都通过阻尼最小二乘校正，使
`||S_A(u,v) - S_B(s,t)|| <= geometryTolerance`。三维输出点取两侧曲面点的
中点，因此到两张曲面的距离不超过该残差的一半。默认残差门限为 `1e-11`。

## 算法

1. 将一般节点向量细化为逐段 Bézier 形式；端点补到 `p+1` 重，内部节点补到
   `p` 重。
2. 对每对可能相交的有理 Bézier 子片做控制网包围盒递归隔离。正权重保证
   有理曲面位于控制网凸包内，包围盒裁剪是保守的，不会因粗网格漏支。
3. 在四个参数 `(uA, vA, uB, vB)` 上建立三方程残差
   `F = S_A - S_B`，用归一化阻尼法方程求解最小二乘 Newton 步，并对每步做
   线搜索和四维约束。
4. 计算 3×4 雅可比矩阵的四个三阶余子式得到切向；用预测-校正沿交线推进。
   曲率变化时自动缩小步长，到达参数边界时在固定边界参数下求根。
5. 按归一化参数空间的距离和切向一致性把种子轨迹缝合为分支，闭环通过回到
   起始点且切向一致判定。
6. 单独检测边界-边界重合曲线，避免把重合段重复报告为普通开放分支；对分支
   间的三维交点补充奇异接触报告。

递归规模由 `IntersectionOptions::maxLeafCells`、`maxSubdivisionDepth` 和
`maxTraceSteps`、`maxOutputSamples` 限制。默认上限下，候选根最多约 40 万
个，输出样本最多 120 万；按默认数据结构估算，峰值远低于 256 MiB。若达到
细分或样本上限，结果会设置
`topology.complete == false` 并写入 `warnings`。

## 已覆盖的回归场景

- 平面-平面开放直线、无交集平行面
- 双七次变权有理平面
- 一般非均匀节点向量与未夹紧节点向量
- 内部闭环、双嵌套闭环
- 参数域截断形成的开放圆弧
- 边界到另一曲面内部的开放交线
- 完全重合的边界曲线
- 单点相切与十字自交分叉
- 非法节点序、非正权重、维度失配、非有限坐标和非法容差
