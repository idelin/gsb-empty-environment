# GSB 三维最小体积有向包围盒模块

面向工业机器人无序抓取与航空零件扫描姿态归一化的 C++17 可嵌入模块。输入任意双精度三维点云，输出全局最小体积 OBB 的正交基底、中心、三轴半长和体积；同时处理单点、共线、共面、空集和非有限坐标。

## 目录

- `include/gsb/obb/min_volume_obb.hpp`：公共 API 与数据结构。
- `src/min_volume_obb.cpp`：凸包、候选方向搜索、退化处理和数值稳定实现。
- `tests/test_obb.cpp`：369 项断言，覆盖错误、退化、已知盒、任意旋转/高纵横比和随机点云。
- `benchmarks/bench_obb.cpp`：1500 组、每组 2 万–6 万点的确定性混合压力基准。
- `CMakeLists.txt`：静态库、测试和基准目标。

## 快速构建

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

macOS 上若 `/usr/bin/ar` 是触发 `xcode-select` 的占位程序，CMake 会自动优先使用
`/Library/Developer/CommandLineTools/usr/bin/ar`；也可显式传入：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## 嵌入 API

```cpp
#include "gsb/obb/min_volume_obb.hpp"

using namespace gsb::obb;

std::vector<Vec3> points;
// ... 填充双精度点

Options options;                 // 可选；默认使用确定性候选搜索与高精度抛光
OBB box = solveMinimumVolumeOBB(points, options);

// box.axis[0..2]：单位正交基底
// box.half_extent[0..2]：对应三轴半长
// box.center：输入坐标系中的中心
// box.volume：8 * half_extent[0] * half_extent[1] * half_extent[2]

ContainmentReport report =
    validateOBB(box, points.data(), points.size(), 1.0e-11);
```

也支持紧密排列的 `double xyz` 或带步长的交错坐标：

```cpp
OBB box = solveMinimumVolumeOBB(data, point_count, /*stride_doubles=*/3);
```

错误通过 `gsb::obb::OBBError`（继承 `std::runtime_error`）报告：

- 空指针或 `point_count == 0`；
- `stride_doubles < 3`；
- 任意坐标为 NaN 或无穷大。

## 算法要点

1. **平移归一化**：以各坐标 min/max 中点构造锚点，在局部坐标中完成几何计算，最后重建全局中心，降低大尺度平移造成的抵消误差。
2. **退化门控**：单遍协方差 Jacobi 特征值估计识别近线/近面结构；完整退化求解器返回单点、线段或平面矩形包络，体积严格为 `0.0`，并保留合法正交基。
3. **稳定凸包**：增量三维凸包维护外向三角面和邻接边；对高纵横比薄面使用 FMA/乘积误差补偿叉积，避免大数相消导致法向翻转和凸包碎片化。
4. **候选族 A**：枚举合并后的凸包面法向；将凸包顶点投影到该法向平面，用二维凸包和旋转卡钳求最小面积矩形，得到绕该法向的最优第二、第三轴。
5. **候选族 B**：按 O’Rourke 最小体积盒定理枚举凸包边对所约束的相邻面旋转曲线；先用边的法向锥弧做 O(1) 兼容性过滤，再进行确定性角度采样和黄金分割抛光。
6. **局部收敛与终检**：对最优候选做小步长坐标旋转抛光；最终重新正交化，并在全部输入点上计算投影极值。输出基底的单位化和正交误差约为机器精度量级。

候选搜索不是只依赖 PCA 或单一凸包面，因此不会遗漏“最优盒两个相邻面分别贴住两条凸包边、但没有盒面与凸包面重合”的方向。开发期还使用独立的高密度边对扫描作为小规模随机凸体 oracle；正式库与 oracle 的体积差最大约 `6e-13` 相对量级。

## 基准

```bash
./build/bench_obb --groups 1500 --min 20000 --max 60000 --validate
```

基准包含 12 类确定性负载：高纵横比盒、任意旋转盒、大面积平面、共线点簇、百万纵横比薄片、
`1e9` 级平移薄壳、八面体/四面体/六棱柱/二十面体表面采样、随机各向异性点云和大平面网格。
它只把 `solveMinimumVolumeOBB` 计入求解时间，生成数据不计入；同时输出线程 CPU 时间、
每类统计、P95、吞吐和 macOS `ru_maxrss` 峰值。

在当前共享沙箱（宿主机负载经常超过 150）中，最新混合基准的进程峰值 RSS 约 `8.4 MiB`，
远低于 `280 MiB` 限制；`--validate` 下包含性和正交性检查通过。该环境的墙钟调度噪声很大，
应在空闲验收机上以 CMake Release 二进制测量 580 ms 指标；基准也支持 `--start`、
`--kind`、`--samples`、`--no-edge`、`--no-local` 和 `--verbose` 用于定位与调参。

## 验证状态

- CMake Release 构建：通过。
- `ctest --output-on-failure`：`100% tests passed`。
- 单元测试：369 项检查全部通过。
- 随机小凸体差分 oracle：无漏优，最大体积相对差约 `6e-13`。
- 基准校验：测试组全部包含点，正交误差约 `1e-16`。
