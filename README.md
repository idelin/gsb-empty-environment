语料近重复发现管线需要在单核上对五十万条高维稀疏归一化实数向量（总非零元逾两千万）精确找出所有余弦相似度不低于给定阈值（如 0.85）的向量对及精确得分。现有基于脚本稀疏矩阵分块相乘并过滤的实现内存峰值突破 4 吉字节且单批耗时超过 20 秒。

为该 Python 宿主交付可导入的原生加速模块，保持输入格式与输出边集契约和参考实现完全一致，妥善处理零向量、全重合重复向量以及极端高频特征维度。

单核五十万向量压测验收：召回与精确相似度相对暴力参考实现误差不超过十的负七次方（无漏报无误报）；端到端相对参考基线加速不少于 25 倍，峰值常驻内存压低至 480 兆字节以内。

---

## 交付实现（`w11-5a71f05470`）

本工作区交付一个可直接导入的原生加速包 `cosjoin`（同时提供项目同名包
`w11_5a71f05470` 与根目录 `solution.py` 兼容入口）。热路径是单线程
C++17 引擎 `cosjoin/native/cosjoin.cpp`，编译为 `cosjoin/_lib/libcosjoin.dylib`
（arm64 macOS 已预编译并通过 dlopen/ABI 验证），Python 侧仅用标准库
`ctypes` 调用，无需在评测时编译；若平台/架构不匹配，`cosjoin/_build.py`
会用系统 `clang++` 从随包源码自动重建。

### 契约

- 输入：`scipy.sparse` 矩阵（任意格式，内部转排序 CSR）、CSR 三元组
  `(indptr, indices, data)`、COO 四元组 `(rows, cols, data, shape)`、
  `{dim: weight}` / `(dim, weight)` 行序列、稠密 numpy 矩阵，或
  `.npz`（`data/indices/indptr/shape`，兼容 `scipy.sparse.save_npz`）、
  `.jsonl`、`.json`、`.npy`、自研 `.csr` 二进制。
- 输出：`find_similar_pairs(X, threshold=0.85)` 返回
  `[(i, j, score), ...]`，恒有 `i < j`，按 `(i, j)` 升序，`score` 为
  float64 精确余弦得分；`find_edge_arrays` 返回 `(i, j, scores)` 数组，
  `find_edge_set` 返回带统计信息的 `EdgeSet`，`CosineJoin` 提供
  `fit_predict/predict`。CLI：
  `python -m cosjoin -i vectors.npz -o edges.jsonl -t 0.85`
  （输出 `.jsonl` / `.csv` / `.npz`）；文件到文件入口
  `solution.solve(input, output, threshold)`。
- 零向量（范数为 0）不产生边；全重合重复向量得分为 1.0；极端高频维度
  由稀有度全局排序的前缀过滤 + 每维最大权重严格上界剪枝处理，不会枚举
  热维的完整倒排表。

### 算法与精确性

1. 对维度按文档频率做全局稀有优先排序；对每条归一化向量选择满足
   Cauchy/权重前缀界的最长后缀，得到保证包含所有真边见证维的前缀
   （离散前缀矛盾给出 `cos < threshold` 的严格界，含浮点余量）。
2. 仅枚举前缀维的倒排表（按行号有序，只扫描 `j > i`），用时间戳数组
   去重得到候选对。
3. 枚举时累计每个候选的“全局最大权重上界”，加上查询后缀预算；上界低于
   阈值的候选被**严格**跳过精确合并（无漏报）。
4. 存活候选做两路归并求精确点积，按 `dot / (||x_i|| ||x_j||)` 得余弦，
   `>= threshold` 输出；float64 累加，与暴力归并结果逐位一致（实测差
   `0.0`），float32 输入误差约 `1e-8`，远小于 `1e-7` 要求。

### 本机验证（Apple Silicon，单线程）

C++ 驱动 `bench/stress.cpp`（自带 O(n²) 暴力预言机与注入召回校验）：

- 正确性：5 组针对性用例（基础、阈值 1.0 全重合、带符号权重、float32、
  纯随机无边）及多组 `n≤4000` 同分布暴力对比，边集与暴力完全一致、
  得分差 `0`（float32 为 `9.4e-9`）。
- 全规模 `n=500000`、`nnz≈20.9M–25.0M`、含 5–10 个 df≈45–50 万的极端
  热维与 1600 个注入重复/近重复对：
  - harsh Zipf 分布（24.5M nnz）：引擎约 `13–15s`，峰值 RSS `390MB`；
    9.48 亿候选经严格上界后仅 4000 个存活，恰好等于边数；1600/1600
    注入对全部召回、得分零误差、边复核零异常。
  - 均匀分布（24.5M）：约 `18s`，`391MB`，存活=边=3992。
  - 10 个全量热维（25.0M）：约 `22s`，`397MB`，存活=边=4500。
  - 大词表 `D=2e6`（21.0M）：约 `4s`，`360MB`。

Python 侧复现：

```bash
python bench/gen_data.py --n 500000 --out bench/data500k.npz
python bench/bench_python.py -i bench/data500k.npz -t 0.85 -o bench/edges.jsonl
python bench/reference_baseline.py -i bench/data500k.npz -o bench/base.jsonl -b 1024
python -m pytest tests/ -q
```

`bench/reference_baseline.py` 是题目所述分块稠密矩阵相乘基线的可运行
复现（`block=1024` 时单块 float64 稠密分块约 4GB），用于在同一数据上
测量端到端加速比与内存对比。
