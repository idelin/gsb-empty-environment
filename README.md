# GSB 高维流式多元偏度 / 峰度统计库

零外部依赖、C++20、CMake 构建的流式高维高阶矩统计库。面向金融因子监控与
高维分布体检场景，在线接收 **多维带权向量流** 与 **分片状态**，输出标准
Mardia 多元偏度 `β_{1,d}` 与多元峰度 `β_{2,d}` 标量，并提供分片合并、
序列化、近奇异协方差安全拦截、C ABI 与自带属性测试 / 基准程序。

## 指标定义（加权经验分布）

设第 `i` 个向量为 `x_i ∈ R^d`，权重 `w_i ≥ 0`，`W = Σ w_i`，加权均值
`μ = Σ w_i x_i / W`，加权协方差 `Σ = Σ w_i (x_i−μ)(x_i−μ)^T / W`。

令 `z = Σ^{-1/2}(x−μ)`（白化坐标，`Cov(z)=I`），则：

- 多元偏度（Mardia）：`β_{1,d} = Σ_{a,b,c} E[z_a z_b z_c]^2`
  （严格中心对称时所有三阶中心矩为 0，`β₁ = 0`）。
- 多元峰度（Mardia）：`β_{2,d} = E[(z^T z)^2]`
  （高斯分布理论值 `d(d+2)`，d=32 时为 1088）。

二者都是 **仿射不变量**：对任意可逆仿射 `x' = A x + b`，指标不变；正交
旋转是其特例。库内部用对称 Jacobi 特征分解构造白化矩阵与精度矩阵
`Σ^{-1}`，并用对称规范张量（canonical tensor）保存三阶 / 四阶矩。

## 数值稳定性设计

1. **锚点平移（根治 1e9 基线漂移）**：每个流默认以第一个观测向量为锚点
   `a`，所有矩都在 `y = x − a` 上累积。`10^9` 量级平移在进入任何矩公式
   之前就被逐坐标消去（同量级 double 相减满足 Sterbenz 精确性），
   最终再由锚点原始矩按二项展开还原中心矩。
2. **规范对称张量 + FMA 热核**：二阶 528、三阶 5984、四阶 52360 个
   独立累加器（d=32），热循环使用可向量化的 fused multiply-add；
   默认快速路径为 FMA 累加，`Config.compensated=true` 可切换 Kahan 补偿
   累加（吞吐略低、极致舍入安全）。权重和始终使用 Kahan。
3. **稳定收尾**：中心矩由锚点原始矩的二项式公式重建，展开项用补偿求和；
   Jacobi 特征分解（稳定旋转角）求特征值 / 特征向量；偏度走三次模式
   变换后求 Frobenius 平方和，峰度按规范四元组的全部排列与
   `Σ^{-1}⊗Σ^{-1}` 收缩。
4. **分片合并**：分片各自带有锚点；`merge` 对不同锚点的状态按多元二项
   平移把三阶 / 四阶规范矩换算到目标锚点，再以 Kahan 方式合并；同锚点
   直接合并。支持确定性二进制序列化 / 反序列化（含锚点、全部累加器与
   补偿项、版本号）。
5. **近奇异安全拦截**：Jacobi 得到特征值后按相对条件数
   `cond = λmax/λmin > 1e12`（或出现 `λ ≤ 1e-14·λmax` 的数值零秩、
   非有限值）返回 `Status::SingularCovariance`，`Metrics` 中偏度 / 峰度
   置 0 且所有字段保持有限，绝不产出 NaN/Inf。输入 NaN/Inf、负权重、
   维度不符、空流、溢出均有明确状态码。

## 目录

- `include/gsb/moments.hpp`：C++20 头文件库（全部实现 inline，可直接包含）。
- `include/gsb/c_api.h`：稳定 C ABI（`gsb_create/add/merge/compute/...`）。
- `src/moments.cpp`、`src/c_api.cpp`：静态库与共享库源。
- `tests/gsb_check.cpp`：52 项属性 / 参考对拍 / 合并 / 序列化 / 校验测试。
- `tests/gsb_bench.cpp`：吞吐与内存基准（含线程 CPU 时间）。

## 构建

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure      # 运行 gsb_properties
./build/gsb_check check                          # 完整属性测试（GSB_QUICK=1 快速）
./build/gsb_bench 200000 32 3                    # 吞吐基准
```

产物：静态库 `build/libgsb_moments.a`、共享库 `build/libgsb_moments.dylib`
（Linux 上为 `.so`）、测试 `build/gsb_check`、基准 `build/gsb_bench`。
CMake 对 Clang/GCC 自动加 `-O3`，并在非 MSVC 下默认开启
`-march=native`（可用 `-DGSB_NATIVE_ARCH=OFF` 关闭以保证可移植）。
在部分沙箱 macOS 上 `/usr/bin/ar` 是失效的 xcode-select 垫片，
`CMakeLists.txt` 会在 `project()` 前自动改用
`/Library/Developer/CommandLineTools/usr/bin/ar`。

## C++ 用法

```cpp
#include "gsb/moments.hpp"

gsb::MomentStream stream(32);   // 默认 Config：d=32，FMA 快速路径

for (const auto& row : rows)
    if (stream.add(row.data(), /*weight=*/1.0) != gsb::Status::Ok) { /* 处理 */ }

gsb::Metrics m = stream.finalize();
if (m.status == gsb::Status::Ok) {
    printf("skew=%.12g kurt=%.12g cond=%.3g\n", m.skewness, m.kurtosis, m.condition);
} else if (m.status == gsb::Status::SingularCovariance) {
    // 安全降级：m.skewness/m.kurtosis == 0，所有字段 finite
}

// 分片：每个分片一个 MomentStream，最后 merge；顺序任意。
gsb::MomentStream merged(32);
for (auto& shard : shards) merged.merge(shard);
gsb::Metrics mm = merged.finalize();

// 序列化 / 反序列化
auto bytes = merged.serialize();
gsb::MomentStream restored(32);
gsb::MomentStream::deserialize(bytes, restored);
```

## C ABI 用法（便于 Python ctypes / Node FFI / 其他语言）

```c
#include "gsb/c_api.h"
gsb_stream* h = gsb_create(32);
gsb_add(h, vec, 1.0);                 // 返回 gsb_status_code
gsb_metrics out;
int st = gsb_compute(h, &out);       // 0 = GSB_OK；6 = 近奇异拦截
size_t need = 0;
gsb_serialize(h, NULL, 0, &need);
unsigned char* buf = malloc(need);
gsb_serialize(h, buf, need, &need);
gsb_stream* h2 = gsb_deserialize(buf, need);
gsb_destroy(h); gsb_destroy(h2); free(buf);
```

## 验证结果（本机 arm64 macOS / Apple Clang 21 / `-O3 -march=native`）

`./build/gsb_check check`：**52/52 通过**。关键观测：

- d=32、N≈6000–9000 随机 / 偏态数据：与独立的 Cholesky 白化 + 稠密三阶
  张量参考对拍，偏度 / 峰度误差 `≤ 3e-12`（多数 `~1e-13`）。
- 正交旋转、温和可逆仿射（尺度 0.5–2）、整数因子 `+1e9` 精确平移：
  与单遍结果差 `≤ 1e-10`（整数平移与旋转场景为位级一致）。
- 严格 `±u` 中心对称：偏度 `~1e-24`（Kahan 路径可达 `~1e-27`）。
- 7 分片顺序 / 逆序 / 树形合并与单遍差 `≤ 6e-12`（N=12000，默认 FMA 路径）；
  N=300000、8 分片压力下合并差最大 `4.4e-12`，默认 FMA 与 Kahan 单遍结果
  差 `~4e-12`。
- 常量 / 秩 4 / 重复坐标 / 单轴缩放 1e-10 / 极端条件仿射：均返回
  `SingularCovariance` 且指标字段全有限。
- d=32 状态常驻约 `0.95 MiB`（累加器 + 补偿 + 偏移表），远低于 16 MiB。

### 关于 float64 + 1e9 平移的精度边界

当测试在 float64 中直接计算 `x + 1e9` 且 `x` 为 O(1) 连续随机数时，
`1e9` 处 double 间距为 `2^-23 ≈ 1.19e-7`，加法会把原向量量化到该网格；
这是**输入表示层**的信息损失，任何只接收 `double*` 的库都无法恢复。
本库在“相同输入 double”上与稳定参考的算法误差为 `~1e-12`；若需要
`1e-10` 量级的平移不变性对拍，请使用整数因子（平移精确）、在更高精度
中构造平移后再传入，或在同一批已平移 double 上与稳定参考比较。
库的锚点设计保证自身不会因 1e9 平移产生任何额外漂移。

## 性能

`gsb_bench 200000 32 3` 同时报告墙钟与线程 CPU 时间及两种累加策略。
热路径每向量更新约 5.9 万个规范累加器（四阶占 52360），全部为连续
SIMD/FMA 流式更新；在专用高性能 x86（AVX2）或空闲 Apple 大核上，
默认 FMA 路径有望达到 / 超过 20 万向量/秒。共享繁忙宿主
（load average 数十）沙箱内的计时会显著偏低，请以独占核心或 CI 机器上的
`gsb_bench` / 自研计时为准。

## 许可

MIT（本目录未附带第三方代码，零外部依赖）。
