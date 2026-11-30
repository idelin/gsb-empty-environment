# seccomp-bpf 静态准入核验库

面向容器与微虚拟机沙箱控制面的 C++17 静态核验库。直接接收原始
`struct sock_filter` 字节流或 `code/jt/jf/k` 指令数组，在不加载过滤器前完成
指令合法性检查、路径敏感策略分析和可复现逃逸 witness 生成。库仅依赖 C++17
标准库，不依赖 libseccomp、Linux 内核头文件或第三方 SAT/求解器。

## 功能

- 按 Linux `seccomp_check_filter` 约束检查经典 BPF 指令子集。
- 拒绝越界/反向跳转、常量除零、非法 scratch 索引、未初始化 `M[0..15]`
  读取、未对齐或越界的 `seccomp_data` 绝对加载，以及未知
  `SECCOMP_RET_*` 动作。
- 将 `arch`、`nr`、`instruction_pointer` 和 6 个 64 位参数拆成 16 个 32 位
  符号字，使用区间、已知位与“任一位”约束进行路径敏感分析。
- 检测架构混淆、x32 `__X32_SYSCALL_BIT` 绕过、64 位参数高半部截断、掩码
  外保留位漏检、默认 `SECCOMP_RET_ALLOW` 落入等问题。
- 对发现结果生成具体 `arch/nr/instruction_pointer/args[6]` witness，并用
  内置解释器重新执行确认，避免近似求解误报。
- 支持多过滤器叠加：所有过滤器执行后，按 Linux 动作优先级选择最严格结果；
  同动作时保留先传入过滤器携带的 data。

## 目录

- `include/seccomp_verify/seccomp_verify.hpp`：公共头文件。
- `src/seccomp_verify.cpp`：静态库实现。
- `tests/test_seccomp_verify.cpp`：零外部依赖单元测试。
- `CMakeLists.txt`：静态库与 CTest 配置。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库和测试均启用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

在 Apple CommandLineTools 环境中，CMake 会优先选择真实的
`/Library/Developer/CommandLineTools/usr/bin/ar` 和 `ranlib`，避免
`xcode-select` 包装器影响静态库生成。

## 基本用法

```cpp
#include "seccomp_verify/seccomp_verify.hpp"

using namespace seccomp_verify;

Policy policy;
policy.allowed_architectures = {kAuditArchX86_64};
policy.reject_x32_syscall_bit = true;

// 禁止 clone(56)、ptrace(101)、bpf(321)。
for (std::uint32_t nr : {56U, 101U, 321U}) {
  policy.forbidden_syscalls.push_back(ForbiddenSyscall{nr, {}});
}

// 禁止 mmap(9)/mprotect(10) 的第三个参数带 PROT_EXEC(0x4)。
policy.forbidden_syscalls.push_back(
    ForbiddenSyscall{9U,
                     {ArgumentConstraint{2U, ArgumentPredicate::any_bits_set, 0x4U}}});
policy.forbidden_syscalls.push_back(
    ForbiddenSyscall{10U,
                     {ArgumentConstraint{2U, ArgumentPredicate::any_bits_set, 0x4U}}});

AnalysisResult result = analyze_filter(filter, policy);
if (!result.safe) {
  for (const Finding& finding : result.findings) {
    const Witness& w = finding.witness;
    // w.arch, w.nr, w.instruction_pointer, w.args 可复现该逃逸。
  }
}
```

原始字节输入使用 `parse_filter_bytes()`、`validate_filter_bytes()` 或
`analyze_filter_bytes()`。每个 `sock_filter` 固定按 Linux 结构布局解析为
8 字节小端记录。

## 策略模型

`Policy::allowed_architectures` 为允许的实际 `seccomp_data.arch` 集合。非空时，
任何以其他架构返回 `ALLOW` 的路径都会报告 `architecture_confusion`。

`Policy::forbidden_syscalls` 描述需要拦截的系统调用。某个条目中的所有参数约束
同时成立时，该调用视为违规：

- `equal` / `not_equal`：完整 64 位相等或不相等。
- `any_bits_set`：`(arg & value) != 0`，适合 `PROT_EXEC` 等标志位。
- `all_bits_set`：`(arg & value) == value`。
- `bits_clear`：`(arg & value) == 0`。
- `non_zero`：完整 64 位非零。
- `high32_non_zero`：仅高 32 位非零，用于检测高半部被忽略。

`reject_x32_syscall_bit` 默认开启。x86_64 下只要 `ALLOW` 路径可接受带
`0x40000000` 的 `nr`，就会报告 `x32_bypass`。

## 分析语义

路径状态显式维护：

- `A`、`X` 和 `M[0..15]` 的符号值；
- 16 个输入字的区间、已知 0/1 位和“至少一位为 1”约束；
- 条件跳转产生的等值、范围、位集合或“不等于”路径约束。

位与/位或/位异或会保留精确的位级来源，因此例如对 64 位参数只检查低 32 位的
过滤器仍可在高 32 位自由取值。若遇到无法精确表达的 ALU 组合，结果会标记
`complete=false` 并报告 `analysis_incomplete`，不会错误宣称安全。

每个候选 witness 都会再次执行真实 BPF 语义，并检查组合后的返回动作确实为
`SECCOMP_RET_ALLOW` 且违反策略，才加入 `findings`。

## 多过滤器叠加

`compose_actions(current, candidate)` 按以下优先级选择最严格动作：

```text
KILL_PROCESS > KILL_THREAD > TRAP > ERRNO > USER_NOTIF
             > TRACE > LOG > ALLOW
```

`analyze_stack()` 会先分析每个过滤器，再用完整栈重新执行所有候选 witness；
只有合成后仍为 `ALLOW` 的候选才会报告。这样较严格过滤器可以覆盖较宽松过滤器
的漏洞。

## 测试覆盖

测试包括：

- 非法跳转、除零、未对齐绝对加载、未初始化 scratch、非法返回动作；
- 原始字节解析与原始字节分析；
- x86_64/i386 架构混淆；
- x32 位绕过及其正确屏蔽后的阴性用例；
- 64 位参数高半部截断及同时检查高低半部的阴性用例；
- 掩码外保留位漏检、掩码范围比较；
- 默认 `ALLOW` 分支绕过；
- 多过滤器叠加后严格动作覆盖宽松动作；
- 合法严格白名单过滤器；
- `RET A` 产生非法动作。
