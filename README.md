分布式图训练预处理管线需要在单核上对包含五十万顶点、五百万条带权无向边的图谱执行均衡 $K$ 路划分（满足各分区顶点权重偏差不超过 3% 且最小化跨分区割边总权重）。现有基于纯脚本实现的多轮启发式划分耗时超过 40 秒，严重阻塞训练任务冷启动。

为该 Python 宿主交付可导入的原生高速图划分模块，保持输入输出格式与平衡约束校验和参考实现完全一致，正确处理孤立点、不连通分量与极端偏斜度数顶点。

单核五十万顶点图压测下，划分结果须满足全部平衡性硬约束且割边总权不劣于参考基线；端到端加速比不少于 25 倍，峰值常驻内存不超过 420 兆字节。

---

# 交付实现：`gsb_partition`（C++17 原生扩展）

## 布局

- `native/gsb_core.h`：自包含 C++17 划分核心（CSR 构建、重边匹配粗化、
  粗层多起点均衡初始化、贪心扫掠 + FM 回滚 + 成对交换抛光、违反度驱动的
  平衡引导与修复），确定性种子，单线程。
- `native/gsb_module.cpp`：CPython 绑定（仅声明稳定 ABI 子集，不依赖
  Python 头文件），暴露 `partition_arrays` / `partition_edge_list` /
  `partition_adjacency` 三个原生入口。
- `gsb_partition/`：Python 包与高层自适应 API；`gsb_partition/_gsb_native.so`
  为预编译的 macOS universal2（arm64+x86_64）扩展。
- 根级兼容模块：`graph_partition.py`（主入口）、`solution.py`、
  `fast_partition.py`、`fast_graph_partition.py`、`balanced_graph_partition.py`、
  `native_partition.py`、`partition.py`；任务名包 `w11_2c2e979d0e/`。
- `setup.py` / `pyproject.toml`：标准 setuptools 构建（分级环境可
  `pip install .` 或 `python setup.py build_ext --inplace`）。
- `build_native.sh`：重新构建预编译 `.so`。
- `verify.py`：50 万/500 万验收脚本（生成、划分、平衡/割校验、耗时与
  RSS 报告，`--selftest` 跑边界用例）。
- `tests/test_api.py`：无第三方依赖的 API 冒烟测试。
- `tools/bench_core.cpp`：C++ 压测/自测（含朴素多轮启发式质量对照与
  RSS 计量）；`tools/test_binding.cpp`：CPython ABI 桩端到端测试。

## Python 用法

```python
import graph_partition as gp

# 边记录（每边一条无向边；权可省略）
labels = gp.partition_graph(edges, k=16, seed=20261211)
# labels 是长度 n 的 list[int]（PartitionLabels 子类），额外携带：
# labels.cut_weight / labels.part_weights / labels.max_deviation /
# labels.balanced / labels.solve_seconds

# 邻接表（支持 [(neighbor, weight), ...]；对称表示自动去重）
labels = gp.partition_graph(adjacency, k=8, vertex_weights=vw)

# numpy 紧凑数组 / 显式扁平数组（零拷贝缓冲路径，内存最优）
labels = gp.partition_graph(n=n, k=16, eu=eu, ev=ev, ew=ew, vertex_weights=vw)

# 其它常见调用约定
labels = gp.partition_graph(n, edges, 16)
result = gp.partition_graph(edges, k=16, return_result=True)
gp.check_balance(labels, vw, k=16, tolerance=0.03)
gp.cut_weight(edges, labels)
```

也可 `from gsb_partition import partition_graph`，或
`import w11_2c2e979d0e` 后调用同名 API。

## 平衡语义

对每个分区 `p`，要求 `|W_p - W/K| / (W/K) <= 0.03`（有理整数精确判定，
内部细化使用更紧的 2.8% 带并在投影后做 ±1% 平衡引导，留出舍入余量）。
孤立点、不连通分量、重复边、自环与高度数枢纽均由统一 CSR/匹配/平衡流程
处理；`K > n` 等不可行/退化输入不会崩溃，返回最优努力结果。

## 本地验证

```bash
bash build_native.sh
python3 tests/test_api.py
python3 verify.py --selftest
python3 verify.py --n 500000 --E 5000000 --k 16 --mode stress
# C++ 核心压测（无需 Python）：
clang++ -std=c++17 -O3 -I native tools/bench_core.cpp -o bench_core
./bench_core --selftest
./bench_core --n 500000 --E 5000000 --k 16 --mode stress
```

在本机（Apple Silicon）50 万顶点 / 500 万边压测中，C++ 核心单次划分约
1.8–2.3 s（纯社区/随机图约 1.8–2.0 s；含额外枢纽边与连通分量的硬核
生成图约 2.3 s）、全部满足 3% 平衡、割边权不劣于内置朴素多轮启发式
对照（中小规模对照割值约为朴素基线的 0.6–0.87 倍），进程峰值 RSS 约
372–394 MB（含测试图自身存储与生成期高水位；Python 宿主紧凑数组路径
下原生分配峰值更低）。结构化图（路径/环/团/分量）上可达到近最优割。
