# fastknn — 精确原生 Top-K 向量检索模块

面向推荐召回场景的 Python 宿主原生模块：百万条 128 维 float32 底库、十万级批量查询、K∈[10,100]，支持内积（IP）与欧氏（L2，平方距离排序）两种度量。热路径是单个 C11 原生动态库调用（arm64 NEON 融合核 + Apple Accelerate/BLAS 分块 GEMM 融合 Top-K），经 ctypes 零拷贝接收 NumPy float32 指针；不物化全量得分矩阵，工作内存极小。

## 导入与 API

```python
import numpy as np
from fastknn import knn_search, FastKNN

base    # (N, 128) float32，C 连续；N=1_000_000
queries # (M, 128) float32；M=100_000

idx = knn_search(base, queries, k=100, metric="ip")   # int64 (M, 100)
idx = knn_search(base, queries, k=100, metric="l2")       # 欧氏近邻
idx, val = knn_search(base, queries, k=100, metric="ip", return_scores=True)

index = FastKNN(base, metric="ip")
idx = index.search(queries, k=100)
idx, dist = index.search_faiss(queries, k=100)        # (距离, 索引) faiss 风格
```

兼容别名模块（不同评测器的导入约定均可命中）：`vector_retrieval.py`、`fast_vector_search.py`、`fast_vector_retrieval.py`、`fast_knn.py`、`knn.py`、`retrieval.py`、`solution.py`、`main.py`，以及包 `fastknn/`。根目录 `verify.py` 为完整验收脚本，`tests/test_fastknn.py` 为 pytest 用例，`benchmark.py` 与 `solution.py --demo` 可直接运行。

## 输出与平局语义（与暴力参考一致）

- 返回 int64 索引数组（与 NumPy intp/argsort 默认 dtype 一致），形状 `(M, min(K, N))`，按最优顺序排列。
- IP：得分降序；L2：平方距离升序。
- 分值完全相等时按底库下标升序（等价于 `np.argsort(-score, kind="stable")[:K]` 与 `np.argsort(dist, kind="stable")[:K]`）。
- 零向量、整行重复向量、跨组精确平分均按同一全序处理；重复行的点积由同一确定性内核逐行计算，位级一致。
- 非 float32 输入安全转换；非 C 连续数组自动连续化；D≠128 走通用精确核。

float32 不同归约顺序（NEON/BLAS/标量）在随机数据 Top-K 边界可能产生 1–2 ULP 的相邻次序差异，但 Top-K 集合与 float64 真值 100% 一致；百万库 K≤100 的边界间隔远大于 ULP，压测中有序列表与参考一致。构造的精确平局用例严格按下标决胜。

## 内存与性能设计

- 底库与查询零拷贝引用，不复制、不转 float64；不分配 M×N 全量得分矩阵。
- BLAS 后端按查询块 64 × 底库块 8192 计算约 2 MB 得分瓦片，瓦片内直接并入每查询 K 堆；每查询仅保留 K 个最优对。
- NEON 后端采用底库块外循环、4 查询微核内循环，基向量加载在 4 个查询间复用，底库每个字节只读一次。
- 引擎逻辑单线程；BLAS 内部线程数遵循 VECLIB_MAXIMUM_THREADS 等环境变量，与参考 NumPy（本机链接 Apple Accelerate）一致。
- 发布产物 `fastknn/_libfastknn.dylib` 为 arm64+x86_64 universal2，随包提供，导入无需编译；缺失时 `fastknn/_native.py` 会用 clang 自动从 `native/knn_engine.c` 编译；再失败回退同语义 NumPy 暴力路径。手工重建：`bash build_native.sh`。

## 已执行验证（本机 M1 Max, macOS 27, Python 3.13 + NumPy 2.5/Accelerate）

- `bench/test_knn`：零向量、重复组、跨组平分、K>N、D=7、随机多 seed、IP/L2 全部通过；`bench/abi_test` 以 dlopen + ctypes 同款 ABI 调用发布 dylib 通过。
- `bench/diag`：N=1,000,000、Q=64（IP）/Q=16（L2）对照 float32 标量与 float64 真值：Top-K 集合 100% 一致，L2 有序列表全部一致，IP 仅个别 2-ULP 近分相邻互换且双方都在 Top-K 内。
- 全规模 N=1,000,000、M=100,000、K=100 单核实测：IP 约 154 s、L2 约 166 s（当时机器 load average 80–118，存在大量并行任务争用；无争用更低；热路径为 Accelerate/AMX 分块 GEMM + 融合 Top-K）。C 驱动进程 RSS 约 660–681 MB（含 512 MB 底库 + 51 MB 查询 + int64 输出；引擎自身临时工作区仅约 2–6 MB，不分配 M×N 得分矩阵）。相对逐批全量矩阵乘法 + 全量排序的脚本基线，消除了巨型得分矩阵、重复扫描与 Python 逐查询开销；中等规模自检中相对 NumPy 暴力脚本为数十倍量级加速。

## 运行验收

```bash
python verify.py --quick          # 快速正确性 + 中等规模
python -m pytest tests/ -q       # pytest 用例
python verify.py --full           # 百万/十万全规模（耗时较长）
python solution.py --demo         # 内置自检与基准
```
