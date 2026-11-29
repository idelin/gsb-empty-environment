# eBPF 标量抽象域验证核心

零外部依赖、C++17、header-only 的 eBPF 标量抽象解释库。它实现了 Linux
内核 BPF 验证器的两个核心抽象：

- 三态数 `tnum { value, mask }`：严格保持不变量
  `(value & mask) == 0`，`mask=1` 表示未知位，`mask=0` 表示已知常量位。
- 四重边界区间：64 位无符号 `[umin, umax]`、64 位有符号
  `[smin, smax]`、低 32 位无符号 `[u32_min, u32_max]`、低 32 位有符号
  `[s32_min, s32_max]`，并与 `tnum` 做不动点联合精化。

库还提供比较分支的双向路径收窄/死分支判定，以及一个可执行的精简 eBPF
寄存器标量传播核。所有代码均以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 通过编译。

## 目录与构建

```text
include/
  ebpf/tnum.hpp       三态数与全部位运算/算术运算
  ebpf/bounds.hpp     四重区间类型与位型转换
  ebpf/reg.hpp        标量状态、联合精化、不动点同步
  ebpf/ops.hpp        64/32 位 ALU 传播、回绕安全区间运算
  ebpf/branch.hpp     比较分支收窄、死分支判定
  ebpf/machine.hpp    精简寄存器机与路径工作列表分析器
  ebpf_verify.hpp     汇总头文件
src/ebpf_verify.cpp   可选静态伴生库（仅版本符号）
tests/                单元测试与可靠性模糊测试
```

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# 也可直接指定规模和种子复现
./build/tnum_tests
./build/soundness_fuzz 50000 0x9e3779b97f4a7c15
```

CMake 目标：

- `ebpf::verify` / `ebpf_verify`：header-only 接口库。
- `ebpf_verify_static`：可选静态库目标，便于接入传统构建系统。
- `tnum_tests`、`soundness_fuzz`：单元与可靠性测试。

## 快速使用

```cpp
#include <ebpf_verify.hpp>

using namespace ebpf;

RegState x = RegState::unknown();
x.bounds.umin_value = 0;
x.bounds.umax_value = 100;
x.sync();                         // 四重区间 + tnum 不动点

BranchPaths gt =
    branch_narrow(x, RegState::constant(50), CompareOp::JGT);

if (gt.true_possible)
    assert(gt.dst_true.bounds.umin_value >= 51);  // x > 50 分支
if (gt.false_possible)
    assert(gt.dst_false.bounds.umax_value <= 50); // x <= 50 分支

RegState plus3 =
    apply_alu(x, RegState::constant(3), AluOp::Add, false);
RegState low32 =
    apply_alu(x, RegState::constant(3), AluOp::Add, true);
```

`RegState` 的具体值集合定义为所有约束的交集：

```text
{ v | v ∈ [umin, umax]
    ∧ (s64)v ∈ [smin, smax]
    ∧ (u32)v ∈ [u32_min, u32_max]
    ∧ (s32)(u32)v ∈ [s32_min, s32_max]
    ∧ (v & ~var_off.mask) == var_off.value }
```

任何精化步骤都只会删除不可能满足全部约束的值。`valid == false` 表示状态
已被证明为空，可用于死分支判定。

## tnum 数学实现

### 不变量与构造

- `tnum::constant(v) = {v, 0}`
- `tnum::unknown() = {0, ~0}`
- `tnum::contains(v) = ((v & ~mask) == value)`
- `tnum::well_formed() = ((value & mask) == 0)`

### 精确位运算

`tnum_and/or/xor` 使用内核的 alpha/beta 掩码公式；`tnum_intersect` 的两参数
版本保持内核“冲突位视为未知”的保守语义，内部精化使用
`tnum_intersect_precise`：任一侧固定的位在交集中固定，双方固定值冲突则返回
空集。

### 加减与乘法

加减法使用内核的进位传播公式：

```text
add: sm = a.mask + b.mask
     sv = a.value + b.value
     sigma = sm + sv
     chi = sigma ^ sv
     mu = chi | a.mask | b.mask
     result = { sv & ~mu, mu }

sub: dv = a.value - b.value
     alpha = dv + a.mask
     beta = dv - b.mask
     chi = alpha ^ beta
     mu = chi | a.mask | b.mask
     result = { dv & ~mu, mu }
```

`tnum_mul` 使用内核的高位乘加 `hma` 算法：

```text
acc = const(a.value * b.value)
acc = hma(acc, a.mask, b.mask | b.value)
acc = hma(acc, b.mask, a.value)
```

其中 `hma(acc, x, y)` 对 `y` 的每个置位 bit，把 `{0, x}` 左移后加到 `acc`。

### 移位

- 逻辑左移：`{value << s, mask << s}`
- 逻辑右移：`{value >> s, mask >> s}`
- 算术右移：对 `value` 和 `mask` 分别做符号扩展移位
- 移位量遵守 eBPF 规则：64 位取低 6 位，32 位取低 5 位

### 区间到 tnum

`tnum_range(lo, hi)` 取 `lo ^ hi` 的最高不同位，令该位及其以下全部未知，
其上共同前缀保留为确定值：

```text
bits  = fls64(lo ^ hi)
delta = (1ULL << bits) - 1
tnum  = { lo & ~delta, delta }
```

因此 `tnum_range(8, 16) = {0, 0x1f}`，覆盖整个 `[8, 16]`；当
`lo > hi` 时返回完全未知（可靠但偏松）。

## 四重区间与不动点精化

`RegState::sync()` 反复执行下列内核风格步骤，直到没有变化：

1. `update_reg_bounds()`：从 `tnum` 导出
   `[value, value|mask]`、带符号投影和低 32 位投影，裁剪四个区间。
2. `reg_deduce_bounds()`：有符号/无符号 64 位区间不跨符号位时互相收窄。
3. `reg_bound_offset()`：把 `var_off` 与
   `tnum_range(umin, umax)`、`tnum_range(u32_min, u32_max)` 求精确交集。
4. `update_reg32_from_64()` / `update_u_from_u32()`：当 64 位区间落在同一
   `2^32` 块内时，与低 32 位区间互相收窄。
5. `reg32_deduce_bounds()`：32 位有符号/无符号区间在 32 位符号位不跨越时
   互相收窄。

每一步都是交集操作，因此有限域内必然收敛；实现上限 64 轮仅作防御。

## ALU 传播与回绕

- 64 位区间加减乘分别使用回绕安全的端点传播；端点溢出时退化为全范围，
  但 `tnum` 仍保留精确的位级/进位信息。
- 32 位 ALU 先按 32 位模运算传播，再**强制截断 tnum 到低 32 位并零扩展**。
  这保证 bit31 的进位绝不会污染 bit32 及以上。
- `ALU64` 同时传播低 32 位子寄存器区间：加、减、乘、位运算和左移直接使用
  低 32 位语义；逻辑右移/算术右移等依赖高位信息的操作从结果 `tnum` 和
  四重区间重新推导。
- 变量移位按 0..63（或 0..31）枚举固定移位结果后取可靠并集；即使移位量
  抽象状态很宽，也不会漏掉具体结果。

核心接口：

```cpp
RegState apply_alu(const RegState& dst, const RegState& src,
                   AluOp op, bool is32);
RegState apply_alu_imm(const RegState& dst, uint64_t imm,
                       AluOp op, bool is32);
```

`AluOp` 覆盖 `Add/Sub/Mul/And/Or/Xor/Lsh/Rsh/Arsh/Neg/Mov`。

## 分支收窄与死分支

`branch_narrow(dst, src, op, is32, same_value)` 一次性返回 True/False 两条
路径的四份寄存器状态，以及 `true_possible` / `false_possible`：

```cpp
struct BranchPaths {
    RegState dst_true, src_true;
    RegState dst_false, src_false;
    bool true_possible, false_possible;
};
```

关系对应：

| 指令 | True 分支 | False 分支 |
|---|---|---|
| `JGT/JSGT` | `x > y` | `x <= y` |
| `JGE/JSGE` | `x >= y` | `x < y` |
| `JLT/JSLT` | `x < y` | `x >= y` |
| `JLE/JSLE` | `x <= y` | `x > y` |
| `JEQ` | `x == y` | `x != y` |
| `JNE` | `x != y` | `x == y` |

无符号/有符号严格关系分别使用对应区间收窄，例如：

```text
x < y  =>  x.max <= y.max - 1,  y.min >= x.min + 1
x <= y =>  x.max <= y.max,      y.min >= x.min
```

相等分支还会对 `tnum` 和四重区间取交集；不等分支在常量单值可表示时排除
该值。以下情况会被判定为死分支：

- 任一区间变为 `min > max`；
- 精确 `tnum` 交集冲突；
- 严格比较在类型边界上无解（如 `U64_MAX < y`）；
- 常量比较结果决定路径不可达；
- 同一寄存器自比较的恒真/恒假关系（`same_value=true`）。

`JMP32` 只收窄低 32 位区间和低 32 位 `tnum`，不会错误地抹掉 64 位符号位。

## 精简传播核

`ScalarMachine` 提供 11 个 eBPF 寄存器的标量 ALU/分支操作。
`analyze_program()` 接受 `MiniInsn` 序列，使用工作列表执行路径敏感抽象解释：

- ALU 转换后继续传播；
- 条件跳转分别投递 True/False 路径；
- 汇合点对区间取凸包、对 `tnum` 取并集 hull；
- 统计静态死边、可达出口、非法路径与步数上限。

## 可靠性测试

`tests/fuzz_soundness.cpp` 采用“先构造具体成员，再构造包含它的抽象状态”
的方法，避免只测试全未知的平凡状态：

1. 随机生成具体值 `x`。
2. 随机生成包含 `x` 的 `tnum` 掩码、64/32 位有符号/无符号区间。
3. 另生成一组多成员状态，由 4 个具体成员的最小/最大包络构造四重区间，
   执行 `sync()` 后断言所有成员仍在状态中。
4. 从状态中采样多个具体成员。
5. 对每个具体成员执行真实运算/比较，断言结果 100% 落入抽象结果。
6. 对分支同时检查：匹配方向的具体值必须落入对应收窄状态；若某方向被判死，
   该方向的任何采样具体值都会触发失败。

默认 30,000 组抽象状态（约 530 万条属性断言）；50,000 组时约 890 万条。
测试还包含：

- 全部 10 种比较指令的常量边界矩阵；
- 64/32 位 0/1/符号位/最大值的 ALU 与移位边界；
- 变量移位；
- `tnum` 随机成员枚举与乘法；
- 历史 CVE 形态（32 位子寄存器边界类）：
  - `CVE-2020-8835`：ALU32 进位/截断未正确影响 64 位边界；
  - `CVE-2020-27194`：32 位 OR 等位运算边界跟踪错误；
  - `CVE-2021-3490`：ALU32 位运算后高位未清零；
  - 32 位比较错误影响 64 位符号位；
  - 32 位算术右移误用 bit63 作为符号位；
  - 加减乘溢出回绕；
  - `tnum` 与区间不一致导致的错误死分支。

多随机种子复现：

```bash
for s in 1 2 3 4 5 6 7 8; do
  ./build/soundness_fuzz 50000 "$s" || exit 1
done
```

Sanitizer 验证：

```bash
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
    -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iinclude tests/test_tnum.cpp -o build/tnum_tests_san
ASAN_OPTIONS=detect_leaks=0 ./build/tnum_tests_san
```

## 范围说明

该库聚焦标量值域与分支路径，不包含指针类型、map/helper 校验、栈槽生命周期
或完整 eBPF CFG 剪枝。`analyze_program()` 是用于演示集成的精简工作列表核，
对带环程序设置步数上限；生产级验证器可替换为正式 CFG 与状态剪枝策略。

## 参考

- Linux `kernel/bpf/tnum.c`:
  <https://kernel.googlesource.com/pub/scm/linux/kernel/git/geert/renesas-drivers/+/refs/tags/v5.9-rc1/kernel/bpf/tnum.c>
- tnum 乘法算法论文:
  <https://arxiv.org/abs/2105.05398>
- Linux eBPF verifier 文档:
  <https://www.kernel.org/doc/html/latest/bpf/verifier.html>
