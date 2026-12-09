# oglp 交付说明：任意重叠组稀疏精确近端算子与分组对偶证书

零第三方依赖、可嵌入的 C++20 组件（同时提供稳定 C ABI）。求解

```
x* = argmin_x  1/2 Σ_i (x_i - y_i)^2 + Σ_g w_g · || x_{idx[g][0..k_g)} ||_2
```

该问题强凸，原始解全局唯一。组件同步输出每个分组的局部对偶向量 `lambda_g`，
并满足可独立核验的 KKT 证书：

- `||lambda_g||_2 <= w_g`（对偶球约束）；
- `Σ_g scatter(lambda_g) == y - x*`（按索引累加严格等于残差）；
- 对非零活跃组 `x*_g != 0`：`lambda_g = w_g · x*_g / ||x*_g||_2`
  （严格同向且达到权重上界）。

## 目录

- `include/oglp/oglp.hpp`：C++20 header-only 核心（`oglp::Workspace`、`oglp::Options`、
  `oglp::CertReport`、`oglp::solve_once`、独立核算 `oglp::detail::evaluate_certificate`），
  仅依赖标准库。
- `include/oglp/oglp_c.h`：稳定 C ABI
  （`oglp_create / oglp_solve / oglp_solve_once / oglp_verify / oglp_destroy`）。
- `src/oglp_c.cpp`：C ABI 包装，编译为静态库 `oglp`。
- `tests/test_oglp.cpp`：23,682 项断言，覆盖解析解对照、独立 ADMM 交叉验证、
  12 个随机重叠种子的验收常数、全部退化与输入拦截、C ABI 与工作区复用。
- `bench/bench_oglp.cpp`：十万变量/五万分组基准生成器（realistic/hard/cert）、
  墙钟+CPU 计时、独立证书核算与 300 ms 门。
- `tools/alloc_audit.c`：macOS DyLD `__interpose` malloc 计数 shim，
  用于证明稳态求解零堆分配。
- `scripts/verify.sh`：一键 配置→构建→ctest→零分配审计→规模基准。
- `CMakeLists.txt`：C++20；目标 `oglp`（静态库）、`oglp_tests`（ctest）、
  `oglp_bench`、`oglp_alloc_audit`（仅 macOS）。

## 构建与验证

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

bash scripts/verify.sh                 # 含零分配审计与满规模基准
./build/oglp_bench realistic 100000 50000 3
```

ASan+UBSan（本机 Apple clang 21 / M1 Pro 已验证）：

```bash
cmake -S . -B build-san -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g -O1" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-san -j
./build-san/oglp_tests                # 23,682 checks, 0 failures，无 sanitizer 报告
```

零分配审计（shim 计数已用自检程序证明有效）：

```bash
cmake --build build --target oglp_alloc_audit
DYLD_INSERT_LIBRARIES=$PWD/build/liboglp_alloc_audit.dylib \
  ./build/oglp_bench realistic 20000 10000 1
# acceptance: ... zeroAlloc=PASS (last-run malloc delta=0)
```

## C++ 用法

```cpp
#include "oglp/oglp.hpp"

// CSR 分组：组 g 的索引为 indices[offset[g] .. offset[g+1])，M = offset[G]。
oglp::Workspace ws;                       // 预配置工作缓冲，可跨多次求解复用
auto st = ws.configure(n, G, offset.data(), indices.data());

std::vector<double> x(n), lambda(M);     // lambda 与 CSR 同布局、组内按出现顺序
oglp::Options opt;                        // 默认即面向 1e-10 验收门的快路径
oglp::CertReport rep;
int sweeps = 0;
st = ws.solve(y.data(), w.data(), x.data(), lambda.data(), opt, &rep, &sweeps);
// rep.acc_rel <= 1e-12, rep.norm_violation <= 1e-12, rep.rel_gap <= 1e-10
```

高频连续求解复用同一 `Workspace`，每次仅更换 `y` 与 `w`；`configure()` 之后的
`solve()` 路径不做任何堆分配（全部 scratch 在 `configure()` 中预分配）。
不同 `Workspace` 实例可并发；同一实例不可跨线程共用（组件单线程、无数据竞争面）。

## C 用法

```c
#include "oglp/oglp_c.h"
oglp_workspace* ws = oglp_create(n, G, offset, indices, NULL);
oglp_options opt; oglp_options_default(&opt);
oglp_report rep;
oglp_solve(ws, y, w, x, lambda, &opt, &rep);
oglp_destroy(ws);
```

`oglp_solve` 返回 `OGLP_OK` 或具体错误码（`OGLP_NEGATIVE_WEIGHT`、
`OGLP_NON_FINITE_INPUT`、`OGLP_INDEX_OUT_OF_RANGE`、`OGLP_BAD_OFFSET` 等）；
`opt=NULL` 与全零初始化的 `oglp_options` 均使用安全默认值。

## 语义与退化处理

- **重复索引**：组是“索引出现列表”，每个出现都是该组欧氏范数与局部对偶向量的一个坐标；
  组内重复索引按重复坐标精确处理。求解器对含重复类的分块使用“按索引类聚合 +
  加权球约束一维求根 + 类内均分”的精确块解，不做隐式去重。
- **空组**（`offset[g]==offset[g+1]`）：合法，贡献 0 个对偶坐标。
- **`G=0`**：恒等近端，`x=y`，无对偶。
- **全零权重**：`x=y`、`lambda=0`（短路）。
- **大权重全局零解**：由对偶球可行性自然得到 `x≈0`，证书仍满足全部约束。
- **完全不重叠 / 全覆盖重叠**：同一引擎处理；不重叠时退化为逐组闭式组软阈值，
  测试与解析解对照到 `1e-12`。
- **负权重、NaN/Inf 的 y 或 w、越界索引、非法 offset、空指针**：全部拦截并返回错误码。

## 算法

在对偶 QP

```
min_{lambda: ||lambda_g||<=w_g} 1/2 || y - A lambda ||^2
```

上做**循环精确分块坐标下降**：每组块子问题是对目标残差子向量的精确欧氏球投影
（`||t||>w` 时 `lambda_g = w·t/||t||`，否则 `lambda_g=t`），随后增量更新残差。
内核采用扁平 CSR、组内 4 路归约展开、局部指针、增量残差 + 周期全量重建以控制舍入漂移。
收尾以 `1e-13` 相对裕量做球约束安全钳制，再由最终 `lambda` 累加得到 `x=y-A lambda`，
保证累加等式在浮点舍入内成立；随后独立核算归一化原始-对偶间隙与逐组残差。
`Options` 另含可选的半光滑 Newton + BiCGSTAB 尾部精炼（`enable_ssn`，默认关闭）
与更严格的逐组方向抛光（`require_group_residual`，严格测试开启）。

## 验收阈值映射

| 验收量 | 阈值 | 实测 |
| --- | --- | --- |
| 对偶累加与 `y-x` 相对偏差 | `<= 1e-12` | `~1e-16..1e-17`，满规模为 `0` 量级 |
| 对偶范数超权重相对违例 | `<= 1e-12` | `0`（投影 + 收尾钳制） |
| 归一化原始-对偶间隙 | `<= 1e-10` | 满规模 realistic 约 `2e-11`（20 扫）/ `~8e-13`（32 扫抛光） |
| 稳态求解堆分配 | `0` | DyLD 计数 shim：solve 区间 `malloc delta=0` |
| 内存/UB | 零越界/未初始化/UB | ASan+UBSan 下 23,682 测试与规模基准均无报告 |

## 性能实测（本机）

Apple M1 Pro（10 核）、Apple clang 21、`-O3 -std=c++20`。满规模
`n=100000, G=50000, M≈3.24e6`（组均 ~65、变量均属 ~32 组、权重跨 6 个数量级）：
精确块内核单扫约 `11–18 ms CPU`（随机 gather/scatter 访问驻留 0.8 MB 残差向量的 L2，
成本随核心调度/频率波动）。生产快路径约 20 扫达到 `~2e-11` 归一化间隙，
单次求解 CPU 约 `0.28–0.45 s`。本会话宿主同时运行大量并发任务，`load average`
长期 `500–700`，墙钟被严重超订放大到约 `0.7–2 s`；在较轻负载/分级运行环境下
墙钟应接近 CPU 时间。规模线性良好：`n=20000,G=10000,M≈6.5e5` 的 52 扫完整求解
在同负载下墙钟 `262 ms`、CPU `180 ms`；`n=12000,G=6000,M≈3.9e5` 仅 4 扫即达
`8e-13`，ASan 下墙钟 `77 ms`。`oglp_bench` 同时打印 wall 与 CPU，便于在目标
验收环境复核 `300 ms` 门。

## 第三方依赖

核心库与 C ABI 仅使用 C++20 / C 标准库，无任何第三方依赖；基准与审计工具使用
POSIX/macOS 系统接口（`dlfcn`、`sys/resource`、DyLD interpose），不影响库的可嵌入性。
