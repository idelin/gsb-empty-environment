# eBPF 静态安全核验器使用说明

零第三方依赖的 C++17 eBPF 指令流核验器，可直接嵌入用户态加载器。

## 文件结构

- `include/ebpf_guard/verifier.hpp`：公共 API、eBPF 常量、指令构造器、`Options`、`Report` 与 CFG 类型。
- `src/verifier.cpp`：解码、CFG/DFS、抽象解释、区间与 tnum 域、分支收窄、内存边界和泄露检查。
- `tests/test_verifier.cpp`：内置单元测试，覆盖需求规定的六类安全场景。

库和测试均使用以下编译选项，CI 中以 `-Werror` 保证零告警：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## 构建与测试

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接运行测试二进制：

```bash
./build/ebpf_guard_tests
```

## 加载器集成

```cpp
#include "ebpf_guard/verifier.hpp"

using namespace ebpf_guard;

Options options;
options.unprivileged = true;
options.map_value_sizes[1] = 64; // pseudo map immediate key -> value bytes

std::vector<Instruction> program;
const std::vector<Instruction> map_load =
    make_ld_imm64(1, 1, BPF_PSEUDO_MAP_FD);
program.insert(program.end(), map_load.begin(), map_load.end());
program.push_back(mov64_reg(2, 1));
program.push_back(load_mem(BPF_W, 0, 2, 0));
program.push_back(alu64_k(BPF_ALU_MOV, 0, 0));
program.push_back(exit_insn());

Report report = verify_program(program, options);
if (!report.valid) {
    for (const Issue& issue : report.issues) {
        // issue.instruction 是 8 字节指令槽下标；LD_IMM64 占两个槽。
        // error_code_name(issue.code) 可用于加载器日志/拒绝原因。
    }
}
```

原始小端指令字可使用 `decode_words()`；原始字节数组可使用 `decode_bytes()`。`LD_IMM64` 的第二个槽保存高 32 位，CFG 会拒绝跳入该宽指令后半截。

## 核验模型

- **CFG**：校验宽指令截断、跳转越界、跳入宽指令后半截、DFS 灰边回环、不可达指令和缺少 `BPF_EXIT` 的路径。
- **寄存器类型**：`R0-R10` 区分 `NOT_INIT`、`SCALAR_VALUE`、`PTR_TO_CTX`、`PTR_TO_STACK`、`PTR_TO_MAP_VALUE` 和保守的 `MIXED`。
- **标量域**：同时维护 64 位有符号区间、无符号区间和 `tnum(value, mask)`。`ALU32` 先在 32 位域计算，再将结果零扩展到 64 位，同步更新两套边界。
- **分支**：`JEQ/JNE/JGT/JGE/JLT/JLE/JSGT/JSGE/JSLT/JSLE/JSET` 的真假分支分别求交；不可行分支被剪枝。
- **栈**：有效地址必须位于 `R10 + [-512, 0)`，满足自然对齐；逐字节跟踪初始化状态，拒绝未初始化读取和窄读溢出指针。
- **Map**：`PTR_TO_MAP_VALUE + scalar` 的偏移区间及后续固定位移必须满足访问宽度后的上界不超过 map value 大小。
- **泄露防护**：非特权策略拒绝指针或指针可能值进入 `R0`/`BPF_EXIT`，拒绝将指针写入 Map/Context 缓冲区，并拒绝修改 `R10`。

`BPF_CALL` 被建模为可能返回标量或指针的外部不透明调用，因此其 `R0` 被标记为 `MIXED`；这避免把未知 helper 的返回值错误地当作可安全返回用户态的标量。
