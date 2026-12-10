# 三维精确最小包围球

本组件使用纯 C++20 标准库实现三维双精度点集的最小包围球，构建产物为可静态链接的 `libmin_enclosing_sphere.a`。

## 接口

头文件：`include/min_enclosing_sphere.hpp`

- `geom::Point3`：三维 `double` 坐标点。
- `geom::Sphere3`：球心与非负半径。
- `geom::minimumEnclosingSphere(std::span<const Point3>)`：计算最小包围球。
- 空点集抛出 `geom::InvalidPointSetError`。
- 任一坐标为 NaN 或正负无穷时抛出 `geom::NonFiniteCoordinateError`。

## 算法与数值策略

- 使用固定种子的确定性增量排列，输出不依赖运行时调度或未指定随机状态。
- 主求解过程完全迭代，没有递归调用，因此不存在深递归栈溢出风险。
- 边界集合最多包含四个点；单点、两点、三点、四点分别构造对应低维边界球。
- 三点使用局部归一化后的 Gram 闭式解，四点使用完整选主元 Gauss-Jordan 消元。
- 内部球心和边界求解使用 `long double`，最终 API 仍返回 `double`。
- 返回前重新扫描全部输入，以输出球心到最远点的距离做一次上取整作为半径，保证所有点均被覆盖。
- 时间复杂度为随机增量算法的期望线性复杂度；额外工作内存主要为一个 32 位索引数组。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

如果系统归档工具的 shim 不可用，可显式指定 Command Line Tools：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## 基准

```sh
./build/mes_benchmark [point_count] [mode]
```

模式说明：

- `0`：球内/球面点，含大量重合点。
- `1`：共线退化点，含重合点。
- `2`：共面退化点，含重合点。

本环境 Apple clang、单线程、一千万点实测：

| 模式 | 耗时 | 输入加索引内存 | 覆盖缺口 |
| --- | ---: | ---: | ---: |
| 球面/球内 | 0.395 秒 | 267.03 MiB | 0 |
| 共线 | 0.742 秒 | 267.03 MiB | 0 |
| 共面 | 1.464 秒 | 267.03 MiB | 0 |

四十点朴素枚举基线与增量求解的半径误差为机器精度量级；同一小集上最终实测加速约 122 到 385 倍。一千万点的工作内存低于 450 MiB 要求。
