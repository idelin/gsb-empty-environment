# seccomp cBPF verifier

面向容器运行时和沙箱策略加载器的 C++17 静态核验库。库在调用
`prctl(PR_SET_SECCOMP, ...)` / `seccomp(2)` 装载过滤器之前完成两阶段检查：

1. 严格检查 `struct sock_filter` 风格的经典 BPF 字节码是否属于 seccomp 合法子集；
2. 对 `seccomp_data` 做路径敏感符号执行，发现架构、x32 ABI、64 位参数截断、
   高危系统调用和 TRACE/USER_NOTIF 放行风险，并输出可直接重放的反例。

实现仅依赖 C++17 标准库，不依赖 Linux 头文件或第三方组件。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

库自身和测试均以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。也可以直接使用编译器：

```sh
c++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
    -Iinclude src/seccomp_verifier.cpp your_loader.cpp \
    -o your_loader
```

## 快速使用

```cpp
#include "seccomp_verifier.hpp"

seccomp_verifier::FilterProgram program = make_policy_filter();

seccomp_verifier::VerificationResult result =
    seccomp_verifier::verify(program);

if (!result.ok()) {
    for (const auto& diagnostic : result.diagnostics) {
        // 编译器/指令集错误，不能装载。
    }
    for (const auto& bypass : result.bypasses) {
        // bypass.input 是 {arch, nr, instruction_pointer, args, result}
        // 可直接构造成 SeccompData 重放。
    }
    return false;
}
```

加载器也可以直接验证小端序编码的字节流：

```cpp
auto decoded = seccomp_verifier::decode_filter(bytes, byte_count);
if (!decoded.ok()) {
    // 长度不是 8 的倍数、超过 4096 条等。
}
auto result = seccomp_verifier::verify(decoded.instructions);
```

`encode_filter()` 提供对称的小端序编码。`sock_filter` 的线格式固定为：
`code:le16, jt:u8, jf:u8, k:le32`，共 8 字节。

## 静态指令校验

`verify()` 仅接受 seccomp 的经典 BPF 子集，包括：

- `LD W ABS/LEN/IMM/MEM`、`LDX W LEN/IMM/MEM`
- `ST`、`STX`
- `ADD/SUB/MUL/DIV/OR/AND/LSH/RSH/NEG/MOD/XOR` 的 K/X 形式
- `JA`、`JEQ/JGT/JGE/JSET` 的 K/X 形式
- `RET K/A`、`TAX`、`TXA`

以下情况会产生 `Diagnostic`，且 `ok()` 为 `false`：

- `BPF_LD|BPF_IND`、未知 opcode、非跳转指令携带非零 `jt/jf`
- `seccomp_data` 载入未按 4 字节对齐或越过 64 字节
- `M[16..]`
- 常量除零、常量模零、常量移位计数 `>= 32`
- 跳转目标不在 `[pc+1, N)`，或可达路径越过指令数组末尾
- 可达路径读取未初始化的 A、X、M；控制流合流采用“所有前驱均已初始化”的交集语义
- `RET K` 使用未知 seccomp 动作（默认开启）

所有跳转只能向前，因此不存在环路。每个可达控制流分支都必须落到 `RET`。

## 逃逸分析

分析器建模完整的 64 字节 `seccomp_data`：

| 偏移 | 字段 |
|---:|---|
| 0 | `nr` |
| 4 | `arch` |
| 8 | `instruction_pointer` 高低 32 位 |
| 16 + 8*i | `args[i]` 高低 32 位，i = 0..5 |

符号执行保留表达式、路径约束、A/X/M 内容和分支顺序，然后用约束求解生成
满足路径的具体输入。报告以下 `BypassType`：

- `ArchitectureMismatch`：缺失或无效的 arch 校验；反例使用
  `AUDIT_ARCH_I386` 和对应 i386 系统调用号。
- `X32Abi`：x86-64 arch 下 `nr | 0x40000000` 仍可达 `ALLOW`。
- `ArgumentTruncation`：ALLOW 路径只对 `args[i]` 低 32 位建立条件，未约束高 32 位；
  反例将高 32 位设为 `0xffffffff`。
- `DangerousSyscallAllowed`：默认禁止列表中的 syscall 存在可达 `ALLOW` 路径：
  `ptrace`、`bpf`、`io_uring_setup`、`open_by_handle_at`、`execveat`。
- `UnprotectedTrace` / `UnprotectedUserNotification`：可达返回值会把最终决策交给
  ptrace 监视器或用户态通知处理器。

每条 `Bypass::input` 在写入结果前都会通过具体解释器重放，确认其确实到达目标动作。
若符号路径数或约束搜索达到上限，结果会以 `AnalysisIncomplete` 失败关闭，而不是
静默判为安全。

禁止 syscall 列表和各项检查可通过 `VerificationOptions` 调整：

```cpp
seccomp_verifier::VerificationOptions options;
options.dangerous_syscalls = {
    {"ptrace", 101, 26},
    {"bpf", 321, 357},
};
options.check_trace_notify = false;
auto result = seccomp_verifier::verify(program, options);
```

## 多过滤器合取

`execute_stack()` 按内核动作优先级合并多个过滤器：

```text
KILL_PROCESS < KILL_THREAD < TRAP < ERRNO <
USER_NOTIF < TRACE < LOG < ALLOW
```

左侧更严格。相同动作等级时保留输入顺序中较早的返回值。`merge_return_values()`
可单独用于已有的返回值列表。

## 主要接口

- `decode_filter()` / `encode_filter()`：小端序线格式转换。
- `verify()`：结构校验 + 逃逸分析。
- `execute_filter()` / `execute_stack()`：具体输入解释器和合取求值。
- `merge_return_values()` / `action_priority()` / `action_name()`：动作优先级。
- `seccomp_data_words()`：将 `SeccompData` 展开为 16 个 32 位小端字。
- `default_dangerous_syscalls()`：默认 x86-64/i386 高危系统调用表。

## 测试覆盖

自包含测试覆盖：

- 同时校验 arch、x32 位、五个高危 syscall 和完整 64 位参数的严格过滤器通过；
- 缺失 arch 校验时生成 `AUDIT_ARCH_I386` 与 x32 两个反例；
- 仅比较低 32 位参数时生成高 32 位非零的截断反例；
- 未初始化 A/X/M、越界跳转、非法内存槽、除零和移位越界的拒绝；
- 多过滤器 KILL/ERRNO/TRACE/ALLOW 优先级合并；
- 小端序编解码和解释器 ALU 行为。
