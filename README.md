# 高性能多尺度小波变换模块

本目录提供一个可直接嵌入 C++17 宿主的离散小波变换（DWT）与精确逆变换（IDWT）模块。模块面向任意长度的一维/二维 `double` 信号、最多 12 级多尺度分解，以及正交/双正交紧支集滤波器。

## 特性

- 任意原始尺寸，包括非二次幂及逐级折半后奇偶交替的长度。
- 固定相位下采样与按原始尺寸回裁的逆合成，不会产生末端错位。
- 边界模式：零填充、半采样对称反射、周期延拓、全采样反射，以及可选的
  `Periodization` 非冗余周期化模式。
- 1D、2D 可分离多级分解与满级逆重构。
- 内置 `haar/db1` 至 `db10` 高精度 Daubechies 系数；也可直接输入任意四组
  正交或双正交滤波器系数。
- 对空信号、非法级数、非法边界模式、滤波器长度不匹配、参数溢出和
  `NaN/Inf` 数值抛出 `gsb::wavelet::WaveletError`。
- 无全局状态、无内部线程，可安全嵌入单核实时流水线。

## 接口

```cpp
#include <wavelet/wavelet.hpp>

using namespace gsb::wavelet;

WaveletTransform transform(FilterBank::named("db4"),
                           BoundaryMode::Symmetric);

std::vector<double> signal = /* arbitrary length */;
auto decomposition = transform.decompose(signal, 12);

// approximation 为第 12 级低通系数，details[0..11] 为各级细节系数。
auto reconstructed = transform.reconstruct(decomposition);
```

自定义正交滤波器可由低通滤波器生成四组系数：

```cpp
FilterBank filters = FilterBank::orthogonal_from_lowpass(
    {-0.01059740178506904, 0.032883011666885217,
      0.030841381835560799, -0.18703481171909322,
     -0.027983769416860017, 0.63088076792985903,
      0.71484657055291589, 0.23037781330889659});
```

双正交滤波器直接构造：

```cpp
FilterBank biorthogonal(
    dec_low, dec_high, rec_low, rec_high);
```

二维输入使用行优先存储：

```cpp
auto decomposition2d = transform.decompose2d(image, rows, cols, 8);
auto restored = transform.reconstruct2d(decomposition2d);
```

`Decomposition1D/2D` 保存原始尺寸、每级系数尺寸、各级细节系数和最终近似系数。
由 `decompose*()` 返回的对象带有有限性校验标记；由用户自行构造或从原始指针传入的
系数会重新执行非有限值检查。

## 边界与相位约定

非周期化模式的单级低通、高通系数长度为：

```text
m = floor((n + filter_length - 1) / 2)
```

第 `k` 个系数由 `x[2k+1-j]` 与滤波器抽头 `j` 卷积得到。逆合成按
`q = 2k + j - (filter_length-2)` 累加并裁剪至上一级原始长度。对称模式采用
半采样反射，`Reflect` 采用全采样反射；`Periodic` 采用周期延拓并保留完整的
边界系数，`Periodization` 使用 `ceil(n/2)` 个非冗余系数并在逆变换中周期卷绕。
正交滤波器在 `Periodization` 模式下保持能量守恒。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

测试覆盖多种奇偶/非二次幂尺寸、四种常规边界模式、非冗余周期化、1D/2D、
双正交滤波器、12 级往返、宽动态范围、能量守恒及错误输入。

## 基准

`wavelet_benchmark` 使用单线程连续执行分解与满级逆重构：

```sh
./build/wavelet_benchmark 200 1000003 12 db4 symmetric
```

本机（Apple M1，Release，单线程，200 路、每路 1,000,003 点、12 级、对称边界）
实测典型耗时：`db1` 约 0.33–0.46 s，`db2` 约 0.42–0.64 s，`db4` 约
0.54–0.83 s，`db8` 约 1.0–1.45 s；峰值 RSS 约 51–58 MB。单路 3,999,991 点、
`db4`、12 级时峰值 RSS 约 136 MB。相对 31 s 的常规参照，常见滤波器的批量
加速比约为 45–90 倍，内存显著低于 310 MB。
