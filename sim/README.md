# 设计期参考仿真（Node.js，无 Python 依赖）

交付沙箱内没有可运行的 Python/PyTorch 解释器且网络受限，因此调度与梯度等价的
穷举验证先用 Node 参考实现完成。它们与 `pipeline_interleaved/` 中的 Python 代码
在算法上逐行对应：

- `bounded.mjs` — 有界槽位 interleaved 1F1B 调度器（Python `scheduler.py` 的原型）。
- `test_bounded.mjs` — 对每个 (P,V) 扫描最小无死锁槽位 K，证明 K 只取决于几何、与 M 无关。
- `test_invariant.mjs` — 校验每 rank 驻留槽位 ∈ [0,K]、末态归零、Warmup/Cooldown 纯净。
- `autograd.mjs` — 用 Linear+Tanh+MSE 的手工前/反向，按引擎同款分块与槽位复用编排，
  对 100 种 (P,V,M) 几何（含 M<P 气泡）比对顺序串联网络，损失与梯度相对误差为 0。
- `py_port.mjs` — 把 Python `InterleavedScheduler.build()` 逐行移植回 Node，与
  `bounded.mjs` 参考在 120 种几何下产出完全相同的调度序列与相位标注。
- `pycheck.mjs` — 对所有 `.py` 做括号/缩进/代码块结构静态检查。

运行：`node sim/<name>.mjs`（环境内 Node v23 可用）。
