量化高频策略回测平台需要在单核上对单日一千万条逐笔委托事件（新增、部分撤单、全部撤单、主动成交与价格修改）进行精确撮合状态回放，并在指定采样点同步输出买卖前十档聚合价格与挂单量、订单簿失衡度及成交加权微观价特征。现有纯脚本对象池与有序字典方案单日回放耗时超过 35 秒，严重拖慢研究迭代。

为该 Python 宿主交付可导入的高速原生回放引擎，直接消费紧凑结构化事件数组并输出连续特征矩阵。引擎须严格遵守价格优先、时间优先及撤单/成交量溢出保护规则，准确处理交叉盘异常事件、未知订单号撤单及空档位零除边界。

单核千万事件回放压测要求：全部采样点十档量价与衍生特征与参考引擎误差不超过十的负十二次方；端到端加速比不低于 30 倍（单日千万事件控制在 1.1 秒以内），峰值常驻内存不超过 350 兆字节。

---

# 交付：`hftbook` 高速原生回放引擎

本仓库交付一个可导入的 Python 包 `hftbook`：C++17 原生核心（`hftbook/native/hft_core.hpp` + `hft_abi.cpp`）通过 `ctypes` 以单次调用消费紧凑列数组，输出 `(n_samples, 46)` 的 `float64` 连续特征矩阵。仅依赖 Python 标准库；安装 NumPy 时自动零拷贝并返回 NumPy 矩阵。原生库在缺失/架构不符时由 `hftbook.build_native` 自动用 `clang++/g++` 编译（无需 Python 头文件），仓库同时附带已构建的 arm64 `hftbook/libhftbook.dylib`。

## 快速验证

```bash
python3 check.py            # 边界场景 + 随机差分(vs 纯 Python 参考, 1e-12) + 千万事件性能/内存闸门
python3 tests/test_engine.py
python3 bench.py --legacy   # 千万事件原生计时与对象池/有序字典基线的加速比
make cpp-full               # C++ 优化引擎 vs 独立 std::map 参考的千万事件逐采样差分
```

`check.py` 全部通过时退出码为 0，并写入 `results/check_report.json`。详细语义与列布局见 `docs/SEMANTICS.md`，API 见 `docs/API.md`。

## 用法

```python
import array
from hftbook import replay, generate_events

ev = generate_events(10_000_000, n_samples=2000)   # 紧凑 array 列: B/I/i/i/i
mat = replay(ev, ev.samples)                       # 单次原生回放
mat.as_numpy()          # (2000, 46) float64（有 NumPy 时）
mat.bid_prices          # 买一..买十价格 (列 0..9)
mat.bid_sizes           # 买一..买十聚合量 (列 10..19)
mat.ask_prices / mat.ask_sizes                    # 卖十档 (列 20..39)
mat.imbalance_top10     # 列 40: 前十档失衡
mat.microprice          # 列 41: 最优档挂单量加权微观价
mat.vwap                # 列 45: 累计成交加权价
```

也接受 dict 列数组、NumPy 结构化数组、事件 dict 列表及常见字段别名/中文事件标签；采样点为事件下标（处理该事件后快照），可乱序传入。

## 已验证指标（交付机 Apple Silicon，单核）

- 正确性：手写边界场景、20 万密集随机、**1000 万事件 / 2000 采样全量 46 列**，原生引擎与独立 C++ 参考及 Python 参考最大误差 `0.0` / `≤2.9e-14`（阈值 `1e-12`）。
- 性能：千万事件原生回放 CPU 时间约 **0.86 s**（约 86 ns/事件，~11.5 M events/s），安静环境墙钟约 0.87–1.0 s（闸门 1.1 s）；Python `ctypes` 路径 CPU 与纯原生一致。
- 内存：紧凑输入 170 MB（5 列），原生进程峰值 RSS 约 **228–230 MiB**；`check.py` 含生成器的进程峰值约 **224 MiB**（闸门 350 MiB）。
- 加速比：`bench.py --legacy` 对比 `hftbook.legacy` 的对象池 + 有序价格表基线（结果见 `results/legacy_bench.json`）。
