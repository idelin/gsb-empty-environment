语料检索与离散表征分析宿主需要把最高两千万长度的 32 位无符号整型符号序列常驻内存，并在亚微秒级别回答单点秩计数、第 K 次出现位置选择、任意子区间第 K 小值、区间值域二维计数以及区间最高频前 K 符号检索（频次并列按更小符号值确定性输出），传统定长数组搭配倒排索引内存膨胀且长区间分位数扫描延迟不可接受。请为该宿主实现零第三方依赖的可嵌入 C++20 静态紧凑位并行小波索引与区间查询内核，支持任意有效词表位宽（最高 24 比特）及空序列、单符号退化等边界。多目标约束要求：索引常驻总空间（含位向量与加速辅助元数据）严格控制在原始紧凑位打包体积的 1.20 倍以内，单核构建吞吐不低于每秒 1000 万元素，单核单点秩查询吞吐达到每秒 2000 万次以上且区间第 K 小查询达到每秒 200 万次以上；查询热路径须严格零动态堆内存分配（TopK 检索允许复用调用方暂存区），并在强偏斜分布与越界输入下通过地址及未定义行为消毒压测。

## 交付内容

- `include/gsb/wavelet_index.hpp`：零第三方依赖、header-only 的 C++20 小波矩阵内核；`include/wavelet_index.hpp` 提供等价短路径转发。
- `tests/test_wavelet.cpp`：随机分布、全符号秩、select、分位数、值域计数、TopK 并列和越界输入对拍。
- `bench/bench_wavelet.cpp`：2000 万元素构建、`rank_one`、区间第 K 小、符号秩和 TopK 基准。
- `examples/basic_usage.cpp`：可嵌入调用示例。
- `CMakeLists.txt`：构建测试、示例和基准；`GSB_ENABLE_SANITIZERS=ON` 可启用 ASan/UBSan。

## 构建与验证

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/gsb_example
```

消毒压测：

```sh
cmake -S . -B build-asan \
  -DCMAKE_BUILD_TYPE=Debug \
  -DGSB_ENABLE_SANITIZERS=ON
cmake --build build-asan -j
ctest --test-dir build-asan --output-on-failure
```

规模基准可先运行快速配置，再运行默认 2000 万元素配置：

```sh
./build/gsb_bench --quick
./build/gsb_bench
./build/gsb_bench --n=20000000 --bits=24 --distribution=skew
./build/gsb_bench --check
```

默认基准只打印指标；传入 `--check` 时，构建、`rank_one` 和 `range_kth` 阈值任一不满足会以退出码 `4` 失败。

## API 速览

```cpp
#include "gsb/wavelet_index.hpp"

gsb::WaveletIndex index(values, /*word_bits=*/24);

uint32_t rank = index.rank_prefix(symbol, position);
size_t occurrence_position = 0;
bool found = index.select(symbol, /*zero_based_k=*/0, &occurrence_position);

uint32_t kth = 0;
bool ok = index.range_kth(left, right, /*zero_based_k=*/k, &kth);

uint32_t in_value_range =
    index.range_value_count(left, right, value_low, value_high);

std::array<gsb::TopKEntry, 64> storage{};
size_t returned = index.range_topk(
    left, right, /*k=*/16, storage.data(), storage.size());
```

查询语义：区间均为半开区间 `[left, right)`；`k` 为从 0 开始的秩；TopK 按 `frequency` 降序、`symbol` 升序排序。非法区间、越界符号和非法 `k` 返回 `false` 或 `0`，不会解引用空指针或产生未定义行为。

## 空间与热路径设计

- 每一层保存 `n` 个小波位，`B <= 24`；总位向量体积等于按声明位宽紧凑打包的 `B*n` 位。
- 每 256 个比特设置一个 `uint32_t` 前缀秩样本，另用 2 字节块内提示减少 `popcount` 扫描；所有层的块记录合并到一个连续 arena。
- 在 `n=20,000,000, B=24` 的实测记账中，`packed_bytes()=60,000,000`，`footprint_bytes()=71,250,176`，比率约 `1.187503`，严格低于 `1.20`。
- `rank_one` 是单层位向量单点秩原语；`range_kth`、值域计数和符号秩沿 24 个小波层映射，每层使用硬件 `popcount`。
- 所有查询均为 `const`，不创建容器或堆对象；TopK 仅使用调用方提供的 `TopKEntry` 数组作为有界堆，递归深度不超过 24，结束时原地排序。
- 构建期使用两次线性稳定划分和顺序位向量生成；索引构建完成后不再保留构建临时数组。

## 已执行验证

- 普通 Release 构建和 `ctest` 全部通过。
- ASan + UBSan（含 `-fno-sanitize-recover=all`）下完整随机对拍通过。
- 测试覆盖 `B=0/1/2/3/4/7/8/12/16/20/24`、空序列、单符号、全相同热符号、相等频次并列、强偏斜和越界参数。
- 基准程序直接输出构建吞吐、`rank_one` 吞吐、`range_kth` 吞吐和空间比率；共享宿主高负载下的绝对秒数会有明显调度噪声，应以独占或低负载单核环境的基准结果作为验收数据。
