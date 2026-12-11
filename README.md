# GSB 实对称三对角谱求解库

纯 C++20 标准库实现的实对称三对角矩阵特征值/特征向量求解器，零第三方依赖，使用 CMake 构建。支持全谱或 1-based 闭序位区间，输出升序特征值和列主序单位正交特征向量矩阵。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

构建产物包括：

- `libgsb_tridiagonal.a`：静态库，公开头文件为 `include/gsb/tridiagonal.hpp`。
- `build/gsb_cli` 与 `build/solver`：同一个命令行求解器的两个目标名。
- `build/gsb_tests`：正确性、解析谱、Jacobi 对拍、聚集/病态/区间/错误码测试。
- `build/gsb_benchmark`：规模与性能基准。

## 命令行用法

输入文本格式为：第一行矩阵阶数 `n`，随后 `n` 个主对角元，最后 `n-1` 个次对角元（也接受 LAPACK 风格的 `n` 个次对角值，最后一个忽略）。

```bash
./build/gsb_cli solve \
  --input=examples/matrix5.txt \
  --eigenvalues=eigenvalues.txt \
  --vectors=eigenvectors.bin \
  --range=1:5
```

- `--range=FIRST:LAST`：1-based 闭区间；省略表示全谱。
- `--vector-format=binary`：默认，输出裸 IEEE-754 `double`，按列连续存放，布局为 `vectors[column * n + row]`，无文件头。
- `--vector-format=text`：每个特征向量一行，包含 `n` 个十进制双精度数。
- `--vectors=-`：向量流写到标准输出；摘要 JSON 改写到 stderr，因此 stdout 是纯净的二进制或文本向量流。
- 非法区间、空指针/阶数、非有限输入和求解失败分别返回明确的非零 `gsb::ErrorCode`。

## C++ API

```cpp
#include "gsb/tridiagonal.hpp"

std::vector<double> diagonal(n);
std::vector<double> offDiagonal(n - 1);

gsb::EigenResult result;
gsb::ErrorCode code = gsb::solveTridiagonal(
    diagonal.data(),
    offDiagonal.data(),
    n,
    gsb::ClosedRange::oneBased(2, 10),  // 1-based 闭区间
    result);

if (code != gsb::ErrorCode::Ok) {
    // result.message 给出可读错误；code 可直接分支处理。
}

for (std::size_t j = 0; j < result.count; ++j) {
    double lambda = result.eigenvalues[j];
    const double* v = result.eigenvectors.data() + j * n;
    // v[i] 是第 j 个特征向量的第 i 个分量。
}
```

需要流式处理 50,000 阶全谱时，使用 `gsb::solveTridiagonalStreaming` 和 `gsb::BinaryFileEigenvectorSink`，避免在内存中分配完整 `n*n` 向量矩阵：

```cpp
gsb::BinaryFileEigenvectorSink sink("eigenvectors.bin");
gsb::SolveOptions options;
std::vector<double> eigenvalues;
gsb::ErrorCode code = gsb::solveTridiagonalStreaming(
    diagonal.data(), offDiagonal.data(), n, options, sink, &eigenvalues);
```

## 数值方法

- 精确零次对角边直接切分为独立块，正确处理断开块和全零退化矩阵。
- 每个块按最大绝对元的二的幂缩放，避免超大范数和 15 个数量级次对角跨度引起的溢出/下溢。
- 特征值使用带 Wilkinson 移位的隐式 QR 与尺度安全 Givens 旋转；收敛判据使用机器精度相对阈值。
- 全局合并各块谱并排序，再映射到请求的 1-based 秩区间。
- 特征向量采用复用分解工作区的 Givens QR 逆迭代、确定性初始向量、近距离簇的 Modified Gram-Schmidt 二次正交化和残差驱动精修。
- 不同零分裂块的向量支撑互不相交，因此块间天然正交。

## 精度与资源

`gsb_tests` 覆盖解析常耦合路径、独立稠密 Jacobi 对拍、随机矩阵、`1e-12` 量级近距谱、15 个数量级耦合跨度、精确零分裂、全零矩阵和非法区间。当前实现的特征方程相对残差与最大 Gram 偏差通常在 `1e-14` 至 `1e-15` 量级，满足 `<1e-12` 的验收要求。

50,000 阶全谱显式双精度向量矩阵本身需要 `50000^2 * 8 ≈ 20 GiB`，这是输出信息的固有体积；因此库提供流式落点。流式求解器自身的数值工作内存保持在数十 MiB 量级，远低于 384 MiB 工作内存上限。内存 API 适合请求区间较小或阶数较低的调用；完整 50,000 阶向量应使用流式 sink 或写文件。

## 基准

```bash
./build/gsb_benchmark path 5000 --check
./build/gsb_benchmark path 50000
./build/gsb_benchmark close-diagonal 1000 --check
./build/gsb_benchmark random 1024 --compare-naive
```

基准工况包括 `path`、`random`、`zero`、`cluster-blocks`、`close-diagonal`、`wilkinson` 和 `scale15`。`--check` 会计算范数、Gram 正交误差和相对残差；`--compare-naive` 使用独立的朴素稠密循环 Jacobi 作为参照。
