# cnested — 精确二维卷材排样几何优化库

面向航空复合材料激光下料与精密钣金连续卷材排样的纯标准库 C++20 库。零外部
依赖，CMake 构建。零件轮廓由直线段与圆弧段组成，可带内孔，支持离散旋转角与
最小工艺间隙，目标是把数百个非凸封闭零件紧凑排入定宽卷材并最小化总消耗长度。

## 特性

- **精确圆弧几何**：圆弧不做多边形离散。距离、相切、相交、点包含均基于圆的
  解析方程计算，从根本上消除“离散化过切”。
- **严格零重叠**：横向穿越、面积包含、共线微侵入三类干涉分别检测；相切贴合
  （零距离接触）合法，而 5e-12 量级的侵入会被拒绝（干涉误差远低于 1e-11）。
- **孔内套排**：完整的外环/内孔实体建模，零件可放入其他零件的孔洞内。
- **凹腔互嵌与圆弧相切**：候选位姿包含极值点贴合、垂直堆叠、侧边接触与孔心
  种子，配合卷材感知的 bottom-left 评分实现互嵌。
- **空间哈希宽相**：均匀网格只对邻近曲线对做精确检测，复杂度由朴素 O(n²)
  降为近似线性。
- **完备错误码**：自交/未闭合轮廓、非法孔洞拓扑、超宽无法入卷、缺许可转角等
  均返回明确 `Status`。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

产物：

- `libcnested.a`：核心库（公共头 `include/cnested/nesting.h`）。
- `cnested_tests`：161 项单元/端到端断言。
- `cnested_demo`：圆弧胶囊件 + 带孔板排样，并输出 SVG。
- `cnested_bench [N]`：空间哈希相对朴素逐对方案的单核提速对比。
- `cnested_precision`：相切/微侵入精度验证。
- `cnested_memcheck [N]`：大规模排样与峰值内存（getrusage）。

## 接口概览

```cpp
cnested::NestingInput in;
in.strip_width = 120;          // 卷材定宽（y 方向）
in.clearance   = 0.2;          // 最小工艺间隙
in.restarts    = 6;            // 多起点排序启发式
cnested::Part part;
part.outer   = /* 直线/圆弧闭合环 */;
part.holes   = /* 内孔环 */;
part.allowed_rotations = {0.0, cnested::detail::PI / 2};
in.parts.push_back(part);

cnested::NestingResult r = cnested::nest(in);
if (r.status != cnested::Status::Ok) { /* 错误码处理 */ }
// r.placements: 每件的 rotation 与 pos（world = R*local + pos）
// r.length: 总消耗长度  r.utilization: 面积利用率
```

## 几何与算法

- `math_util.h`：`long double` 向量/圆弧基元、精确包围盒、尺度化容差。
- `distance.h`：段-段、段-弧、弧-弧最小距离与横向穿越判定，共线重叠长度。
- `region.h`：绕数法点包含（兼容圆弧）、解析面积、实体材料判定。
- `validate.h`：闭合性、退化弧、自交、孔洞包含/互斥拓扑校验。
- `spatial_hash.h`：均匀网格宽相，查询按间隙膨胀的包围盒候选。
- `collision.h`：宽相裁剪后的精确可行性、间隙约束、卷材边界、孔内套排。
- `solver.h`：接触候选生成 + 卷材感知 bottom-left + 确定性多起点排序。

## 验证结果（Apple clang 21，arm64，单核 Release）

- 200 个带孔非凸件：空间哈希约 0.1 s，朴素逐对约 7.2 s，**提速约 73×**
  （要求 ≥45×）；且加速方案排样长度更短（1132.4 vs 1240.2）。
- 500 件峰值常驻内存约 **4 MB**（限制 256 MB）。
- 相切接触通过、5e-12 侵入被拒绝，满足干涉误差 < 1e-11。
- 161 项测试全部通过，涵盖向量/距离、圆弧面积与包含、自交、孔洞拓扑、
  超宽报错、间隙、离散转角、凹形互嵌、圆弧排样与孔内套排。

数值类型全程使用 `long double`（目标平台 64 位以上尾数），配合尺度化容差，
在常规钣金/复材尺寸下把残余干涉控制在合同阈值之下。
