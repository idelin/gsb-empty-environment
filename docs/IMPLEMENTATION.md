# Seccomp-BPF 静态核验库 `seccomp_verifier`

纯 C++17、无第三方依赖、可嵌入容器镜像扫描器/沙箱准入服务的经典 BPF
（`struct sock_filter`，8 字节/条）Seccomp 过滤器静态核验库。所有目标均以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译通过（Apple clang 21 /
CMake / Makefile 三种方式均已验证；代码仅使用 C++17 标准库）。

## 目录结构

- `include/seccomp_verifier/seccomp_bpf.hpp` — 唯一公开头文件：BPF/seccomp 常量、`SockFilter`/`SeccompData`、`VerifyOptions`、`Report`/`Finding`/`BypassWitness` 与核验入口。
- `src/raw_parser.cpp` — 原始字节流按小端解码为 8 字节 `struct sock_filter` 记录；长度非 8 倍数时报 `TRAILING_BYTES`。
- `src/bpf_common.cpp` — cBPF 操作码合法性表、ALU 语义、符号表达式竞技场、轻量约束求解与模型生成。
- `src/structural.cpp` — 结构校验、前向 CFG、`BPF_RET` 终止性反向 DP、`M[0..15]` 必初始化数据流。
- `src/symbolic.cpp` — 前向 DAG 路径符号执行，收集每条到达 `SECCOMP_RET_ALLOW` 的路径约束。
- `src/verifier.cpp` — 编排结构校验 → 符号分析 → arch/x32/高危系统调用/参数高位检测，并用真实解释器复核每个见证。
- `src/interpreter.cpp` — 忠实的 cBPF 具体解释器（见证复算，也可供接入方交叉验证）。
- `src/syscall_table.cpp` — 高危系统调用双架构编号表与常见 x86-64 名字映射、`Report` 辅助方法、诊断码名称。
- `tests/test_verifier.cpp` — 自带迷你断言框架的 9 个用例 / 147 项检查（CTest 名 `seccomp_verifier_unit_tests`）。
- `tools/seccomp_scan.cpp` — CLI 扫描器。
- `examples/basic_usage.cpp` — 最小嵌入示例（CMake 目标 `seccomp_example`）。
- `CMakeLists.txt` / `Makefile` — 两套等价构建入口。

## 构建与测试

```sh
# CMake（推荐）
cmake -S . -B build/cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build/cmake -j
ctest --test-dir build/cmake --output-on-failure

# 任务要求的精确标志直接编译测试
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  tests/test_verifier.cpp src/*.cpp -o build/seccomp_tests && ./build/seccomp_tests

# Makefile
make test     # 构建并运行单元测试
make          # 静态库 build/libseccomp_verifier.a + 测试 + CLI + 示例
```

CLI 扫描原始过滤器文件（与 `seccomp(2)` 装载前的指令数组一致）：

```sh
./build/cmake/seccomp_scan build/samples/arch_missing.bpf
# [ERROR] ARCH_CHECK_BYPASS ... verified witness: arch=0x40000003 nr=0
#   concrete path: 0 1 2 3 4 5 6 7
# VERDICT: REJECT (exit=1)
cat good.bpf | ./build/cmake/seccomp_scan -            # 支持 stdin
./build/cmake/seccomp_scan --strict-warnings arg.bpf   # Warning 也按拒绝
```

退出码：`0` 接受（无 Error；普通 Warning 不阻断）、`1` 存在 Error 或
`--strict-warnings` 下存在 Warning、`2` 用法/IO 错误。

## 嵌入 API

```cpp
#include "seccomp_verifier/seccomp_bpf.hpp"
using namespace seccomp_verifier;

Report r1 = verifyRawBytes(bytes.data(), bytes.size()); // 原始 8 字节记录

std::vector<SockFilter> prog = { /* ... */ };
VerifyOptions opt;
opt.forbiddenX8664 = {59, 101, 321, 165, 304, 425};    // 自定义禁列；空=内置六项
opt.enableArchCheck = true;                              // 可逐项开关
Report r2 = verifyProgram(prog, opt);

if (!r2.accepted()) {            // structurallyValid && 无 Error 级 finding
    for (const Finding &f : r2.findings) {
        // f.code / f.severity / f.instructionIndex / f.message
        // f.witness.input 是经真实解释器复算确认能到 ALLOW 的 (arch,nr,args)
    }
}
// 任意输入自行复算：runClassicBpf(prog, SeccompData{...}, &trace)
```

`Report` 提供 `first(FindingCode)`、`all(FindingCode)`、`hasCode`、
`hasWarning`、`archX8664Enforced`、`x32BitBlocked`、`analysisComplete`、
`summary()`。

## 分析方法与检测项

### 1. cBPF 结构合法性

- 指令数窗口 `[1, 4096]`；原始字节长度必须是 8 的倍数。
- 完整 cBPF 操作码表拦截非法编码：未知 class/ALU op/JMP op、非法 LD size/mode
  组合（如 `BPF_DW`、未定义 mode `0xc0/0xe0`）、非法 RET 返回源、
  非 `TAX/TXA` 的 MISC 等。
- 跳转边界：条件跳转目标 `pc+1+jt`、`pc+1+jf`，`BPF_JA` 目标 `pc+1+k`
  （并要求 JA 的 `jt/jf` 为 0）必须落在 `[0, n-1]`。`jt/jf` 为无符号 u8，
  编码上所有跳转天然前向；校验同时覆盖“无负偏移”语义与越界。
- 终止性：从指令 0 做可达性遍历，并利用前向边做下降 DP
  `terminates[i] = RET ? true : all(terminates[succ])`，定位落入数组末尾之外
  或存在非 RET 终点的可达路径，报 `PATH_DOES_NOT_TERMINATE`。
- 数据访问：`BPF_LD|BPF_W|BPF_ABS` 的 `k` 必须 4 字节对齐且 `k+4 <= 64`
  （`AbsLoadMisaligned` / `AbsLoadOutOfRange`）；H/B 宽度按 2/1 字节同理校验；
  所有 ABS 访问都相对 `sizeof(struct seccomp_data)=64`。
- 暂存器：`ST/STX/LD|MEM/LDX|MEM` 的 `k` 必须 `< 16`；对可达 CFG 做
  may/must 数据流（入口掩码为 0，汇合取并/交），读取 `M[k]` 时若不存在
  “所有到达路径都已写过 M[k]”的保证，报 `SCRATCH_READ_UNINITIALIZED`。

### 2. 架构与 ABI 绕过（符号/约束路径分析）

- 在仅含前向边的 DAG 上做路径符号执行：`A/X/M[]` 与 `seccomp_data` 的 16 个
  u32 字（`0=nr, 1=arch, 2..3=ip, 4+2i=args[i]` 低半、`5+2i=args[i]` 高半）
  构成表达式 DAG；每条条件跳转把分支谓词（EQ/NE/无符号 GT/GE/LT/LE、JSET
  位测试、ALU 掩码后的比较）累积为路径约束；不可能的分支经保守矛盾检测剪枝。
- 对每条到达 `SECCOMP_RET_ALLOW`（动作高 16 位 `0x7fff`；`RET A` 额外加入
  `(A & 0xffff0000)==0x7fff0000` 约束）的叶子，施加攻击探针：
  - `arch = AUDIT_ARCH_I386 (0x40000003)`：对应 x86-64 内核上 `int $0x80`
    进入 32 位兼容 ABI（`AUDIT_ARCH_X86_64=0xc000003e`），检测过滤器是否在
    所有 ALLOW 路径上强制 arch；命中报 `ARCH_CHECK_BYPASS`。
  - `nr = 0x40000000 | <高危号>` 与裸 `0x40000000`（`__X32_SYSCALL_BIT`）：
    检测是否缺少 `nr >= 0x40000000` 拦截（或未清位就比较），命中报
    `X32_BIT_BYPASS`。
- 约束求解器做直接等式/位掩码/区间传播加有界候选回溯生成具体模型；随后调用
  忠实解释器对该 `seccomp_data` 真实执行，只有复算返回 ALLOW 才生成 Finding
  与 `BypassWitness`（具体输入 16 个 u32 + 实际执行 pc 轨迹 + 返回值）。
  因此安全发现零误报；求解器不完整只会漏报，并由 `analysisComplete` 暴露。

### 3. 高危系统调用与 64 位参数截断

- 内置双架构编号表（已对照内核 `syscall_64.tbl`/`syscall_32.tbl`）：

  | 系统调用 | x86-64 | i386 (int 0x80) |
  |---|---:|---:|
  | `execve` | 59 | 11 |
  | `ptrace` | 101 | 26 |
  | `bpf` | 321 | 357 |
  | `mount` | 165 | 21 |
  | `open_by_handle_at` | 304 | 342 |
  | `io_uring_setup` | 425 | 425 |

  对每个 `(arch, nr)` 探针在每条 ALLOW 叶子约束上求解并复算，若存在任意
  `(arch,nr,args)` 组合通往 ALLOW，报 `FORBIDDEN_SYSCALL_ALLOWED`（Error，
  含系统调用名、ABI、编号与见证）。策略也可通过 `VerifyOptions.forbiddenX8664`
  传入自定义禁列。
- 参数高位截断：对 `args[0..5]` 分别检查低 32 位字（偏移 `16+8i`）是否被
  `BPF_ABS` 加载且其表达式出现在某条 ALLOW 路径约束中，而高 32 位字（偏移
  `20+8i`）对应的字节区间从未被任何 ABS 加载触及；满足即报
  `ARG_HIGH32_UNCHECKED`（Warning，含 arg 索引与同路径关联的 nr 系统调用名，
  如 `clone=56`/`prctl=157`/`mprotect=10`），并尝试把高半字置 1 生成经解释器
  复核的截断绕过见证。

### 4. 单元测试覆盖（任务书第 4 条）

`tests/test_verifier.cpp` 中的 9 个用例：

1. `rigorous whitelist filter is accepted` — 严谨白名单（arch+x32+0/1/3/60
   白名单）`accepted()`、无任何 Error/安全 finding，原始字节入口同样通过；
   并复算 `(X64,0)=ALLOW`、`(I386,11)`、`(X64,0x4000003b)`、`(X64,59)` 均 KILL。
2. `missing arch check: int0x80 i386 bypass` — 无 arch 黑名单被
   `ARCH_CHECK_BYPASS` 拦截，见证 `arch=0x40000003` 复算 ALLOW；
   `(I386,nr=11)` 具体输入 ALLOW，`(X64,nr=59)` 仍被 KILL；同时命中
   `FORBIDDEN_SYSCALL_ALLOWED(execve,i386,11)`。
3. `missing 0x40000000 x32 guard` — 有 arch 无 x32 守卫的过滤器被
   `X32_BIT_BYPASS` 拦截，`0x4000003b` 复算 ALLOW，且不误报 arch 缺陷。
4. `forward jump out of bounds is rejected` — `jt=20`（目标 22，数组仅 3 条）
   在结构化与原始字节入口均报 `JUMP_TARGET_OUT_OF_BOUNDS@1`；非 8 倍数尾部与
   空输入分别报 `TRAILING_BYTES`/拒绝。
5. `64-bit argument high-32 unchecked` — `clone(56)` 仅校验 `args[0]` 低字
   `0x11`，报 `ARG_HIGH32_UNCHECKED(arg=0)`，见证高半字=1 时复算 ALLOW；
   低字不符仍 KILL；严谨白名单不误报。
6. 全六项高危调用在单条 `RET ALLOW` 过滤器中全部检出 x86-64 ALLOW 路径。
7. 部分黑名单（仅 execve/ptrace）漏 `bpf(321)` 时精确报 bpf 而不报已拦截的
   execve/x64。
8. 结构边界：非法操作码（`0xFFFF`/`0x0E`/ALU 未定义 op）、未初始化 M[0] 读取、
   先写后读 M[0] 通过、ABS 偏移 2 未对齐 / 64 越界 / 60 边界合法、无 RET
   落尾、4097 条超限。
9. 原始 8 字节编解码往返一致。

## 判定语义与资源边界

- `Error`：结构非法或已证实绕过 → `Report::accepted()==false`，准入应拒绝；
  `Warning`：可疑缺陷（高 32 位未检）→ 默认不阻断但应记录，CLI
  `--strict-warnings` 可升级为拒绝；`Info` 为预留观测级。
- 符号探索受 `maxSymbolicStates`（默认 2,000,000）与 `maxAllowLeaves`
  （默认 200,000）约束；超预算或遇到无法精确建模的 `BPF_IND` 动态寻址时返回
  `AnalysisIncomplete`（Error，fail-closed），防止构造性路径爆炸拖垮准入服务。
- 每个安全发现都携带经独立解释器复核的见证；配合
  `-fsanitize=address,undefined` 下 4000 个随机合法过滤器与 4094 条指令决策链
  模糊测试，未发现内存/未定义行为问题。

## 接入建议

准入服务可静态链接 `build/libseccomp_verifier.a`（或直接编译 `src/*.cpp`），
包含 `include/` 后调用 `verifyRawBytes`；对租户策略默认使用 `VerifyOptions{}`
（六项高危表 + 全部检查开启），并把 `Report::accepted()` 与
`analysisComplete` 作为放行条件；`Finding::witness` 可用于审计日志与
策略回显。扫描第三方生成的 `.bpf` 工件时直接传文件字节即可。
