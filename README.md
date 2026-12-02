# SCCP — 稀疏条件常量传播库（Wegman-Zadeck）

一个零外部依赖、可嵌入的 C++17 头文件库，在 SSA 形式控制流图上实现
Sparse Conditional Constant Propagation（Wegman & Zadeck, 1991）。
仅依赖 C++17 标准库，核心实现全部位于 `include/sccp/sccp.hpp`。

## 目录结构

| 路径 | 说明 |
| --- | --- |
| `include/sccp/sccp.hpp` | 全部库代码：IR、三层格、SCCP 引擎、纯函数求值器、结果应用 |
| `tests/interp.hpp` | 参考解释器，复用库的二补码求值器做端到端等价性验证 |
| `tests/test_sccp.cpp` | 236 项断言的测试套件（9 个用例） |
| `examples/demo.cpp` | 最小可运行示例 |
| `CMakeLists.txt` / `Makefile` | 两种构建方式 |

## 算法与三层格

每个 SSA 值维护一个三层格单元，单调性为 `Top → Constant(v) → Bottom`：

- `Top`：定义尚未到达 / 未求值；
- `Constant(v)`：运行时被强制为唯一常量 `v`；
- `Bottom`：可取多个值，证明为非常量。

引擎交替驱动两个工作表直至同时为空：

- **CFG 工作表**：刚变为可执行的控制流边 `(pred, succ)`。首次到达块时
  求值块内指令并入队终止符；每条新可达边都会重新求值目标块的 `phi`，
  从而正确处理循环回边。
- **SSA Def-Use 工作表**：格单元发生变化的指令，触发其所有使用者重新
  求值，并重新调度依赖它的条件终止符。

关键语义：

- **`phi` 仅合并不达边以外的输入**：`phi` 的 meet 只累加来自已标记
  executable 的前驱边的值，死分支输入被忽略。
- **乐观初始化**：所有单元初始为 `Top`，参数为 `Bottom`；`setCell`
  断言格秩单调不降，违规即抛 `std::logic_error`。
- **条件终止符**：条件为 `Top` 时等待，`Constant` 时只走对应边，
  `Bottom` 时两条边都标记可达。

## 整数语义

`computeBinary` / `computeConv` 是与引擎解耦的纯函数：

- 32/64 位（及 i1）有符号/无符号运算按二补码回绕，结果精确截断；
- 移位量按目标位宽取模，算术右移正确符号扩展；
- 比较指令按操作数位宽解释（不会被 i1 结果掩码破坏）；
- 有符号 `INT_MIN / -1` 回绕为 `INT_MIN`，`% -1` 定义为 0；
- **除零 / 取模零返回 `nullopt`，引擎据此降级为 `Bottom`，绝不崩溃**。

## 输出与应用

`Engine::result()` 返回 `FoldResult`：

- `constants`：证明为常量的指令 → 常量位模式；
- `foldedBranches`：可改写为无条件跳转的条件分支（含取/舍目标）；
- `unreachableBlocks`：可安全裁剪的不可达基本块。

`applySccp(cfg, result)` 在原 CFG 上就地物化常量、折叠分支、裁剪死块、
清理失效 `phi` 输入并把单输入 `phi` 降为 `copy`；值/块 id 保持稳定。

## 快速使用

```cpp
#include <sccp/sccp.hpp>
sccp::CFG cfg;
sccp::Id entry = cfg.addBlock("entry");
sccp::Id a = cfg.makeConst(sccp::Ty::i32, 10);
sccp::Id b = cfg.makeConst(sccp::Ty::i32, 1);
sccp::Id sum = cfg.addInst(entry, sccp::Ty::i32, sccp::Op::Add, a, b);
cfg.setReturn(entry, sum);

sccp::Engine engine(cfg);
engine.run();
sccp::FoldResult result = engine.result();   // sum -> 11
sccp::applySccp(cfg, result);
```

## 构建与测试

```bash
cmake -S . -B build && cmake --build build
ctest --test-dir build --output-on-failure
./build/sccp_demo
# 或者：make test
```

## 验证覆盖

- 格代数与 meet 单调性、引擎所有转换的单调秩检查、重复运行幂等；
- 二补码溢出边界（i32/i64 加减乘回绕、`INT_MIN/-1`、移位掩码、
  有符号/无符号比较、截断/符号扩展/零扩展）；
- 嵌套条件死分支：不可达除零不被求值，`phi` 仅合并可达边，折叠后
  解释器结果与原 IR 一致；
- 循环回边 `phi`：循环不变量跨回边保持常量，真正的归纳变量正确降为
  `Bottom`（SCCP 不做循环展开，这是 Wegman-Zadeck 的固有边界）；
- 可达除零安全降级、`Bottom` 操作数上的恒等式折叠（`x*0`、`x^x` 等）；
- 64 组边界/伪随机输入下，优化前后参考解释器返回值与陷阱状态完全等价。
