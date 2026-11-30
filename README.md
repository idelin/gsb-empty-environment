# `ehframe_audit`

面向 ELF64/x86-64 二进制安全网关、崩溃分析沙箱和静态分析服务的内嵌式
`.eh_frame` 审计库。库直接解析原始节内容，不依赖 libunwind、libdwarf、
ELF 解析器或任何第三方组件。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
(cd build && ctest --output-on-failure)
```

库目标本身使用以下选项构建：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

公开接口位于 `include/ehframe_audit.hpp`，静态库目标名为
`ehframe_audit`。

## 快速使用

```cpp
#include "ehframe_audit.hpp"

#include <cstdint>
#include <vector>

ehframe::AuditReport audit_section(const std::vector<std::uint8_t>& bytes) {
    ehframe::Limits limits;
    limits.max_expression_instructions = 2048;
    limits.max_expression_stack = 128;

    ehframe::EhFrameAuditor auditor(limits);
    return auditor.audit(ehframe::ByteView(bytes.data(), bytes.size()));
}
```

调用方必须先检查 `report.ok()`。失败时 `report.first_error()` 返回首个
`Diagnostic`，其中包含稳定的错误码、节内字节偏移和可读说明。

```cpp
const ehframe::AuditReport report = audit_section(section_bytes);
if (!report.ok()) {
    const ehframe::Diagnostic* error = report.first_error();
    // reject the shared object before loading it
}
```

成功报告同时给出已解析的 CIE/FDE 摘要及指令计数：

- `CieRecord`: 版本、augmentation、编码因子、返回地址寄存器、
  `R`/`L`/`P` 指针编码、初始 CFA 指令统计。
- `FdeRecord`: CIE 反向偏移、PC 起点/范围/终点、LSDA 标记、
  CFA/DWARF 表达式指令统计。
- `AuditReport`: 全节 CFA 指令数与表达式指令数。

## 解析与拦截范围

### 记录层

- 支持 32 位 `Length` 和 `0xffffffff` 后接 64 位 Extended Length。
- 严格限制记录体、augmentation data、表达式和节尾边界。
- 识别零长度终止记录；终止符后存在非零字节时拒绝。
- `.eh_frame` CIE 要求 `CIE_id == 0`，仅接受 CIE Version 1 和 3。
- CIE 支持空 augmentation 以及 `z` 引导的 `L`、`P`、`R`、`S`、
  `B`、`G` 字段。
- CIE Version 1 的返回地址寄存器按单字节读取；Version 3 按 ULEB128
  读取。
- FDE 的 `CIE_pointer` 必须以 `CIE_pointer` 字段地址为基准反向定位到
  已解析 CIE 的记录起点。越过节首、指向记录中部、指向 FDE 或指向
  未知记录均拒绝。
- `ULEB128`/`SLEB128` 最多 10 字节，并检查第 10 字节的高位溢出和
  继续位。
- 支持 `DW_EH_PE_absptr`、ULEB/SLEB、u/sdata2/4/8、PC-relative、
  datarel/textrel/funcrel 及 aligned 编码的读取。FDE 初始 PC 必须可
  静态解析为 absolute 或 PC-relative；indirect 与无法解析基址的相对
  编码会被拒绝。
- FDE 范围按同一 data format 读取；负范围、`PC begin + range` 的
  64 位回绕均拒绝。

### CFA 指令层

审计器完整解码标准 CFA 指令集，包括：

- `DW_CFA_advance_loc`、`advance_loc1/2/4`、`set_loc`
- `DW_CFA_offset`、`offset_extended`、`offset_extended_sf`
- `DW_CFA_restore`、`restore_extended`、`undefined`、`same_value`
- `DW_CFA_register`、`remember_state`、`restore_state`
- `DW_CFA_def_cfa`、`def_cfa_register`、`def_cfa_offset`
- `DW_CFA_def_cfa_expression`、`expression`、`val_expression`
- `DW_CFA_def_cfa_sf`、`def_cfa_offset_sf`
- `DW_CFA_val_offset`、`val_offset_sf`
- GCC 的 `DW_CFA_GNU_args_size` 和
  `DW_CFA_GNU_negative_offset_extended`

每次 `remember_state`/`restore_state` 都维护显式状态栈。下溢、超过
`max_state_depth` 以及记录结束时未恢复的残留状态都会拒绝。

x86-64 DWARF 寄存器 0 到 66 可用于普通寄存器规则；CFA 基址寄存器
进一步限制为 0 到 16（GPR/RIP）。所有 signed offset 与编码因子的
乘法、地址 advance 都做 64 位溢出检查，禁止负偏移或大 ULEB 值发生
无符号回绕。

### DWARF 表达式虚拟机

`DW_CFA_def_cfa_expression`、`DW_CFA_expression` 和
`DW_CFA_val_expression` 的字节码通过有界抽象解释执行：

- 按操作码计算精确的栈 pop/push 数量，拒绝栈上溢和下溢。
- `DW_OP_pick`、`dup`、`over`、`swap`、`rot` 等栈操作逐项检查索引。
- 控制流图只允许前向 `DW_OP_bra`/`DW_OP_skip`。任何回边、越界目标、
  指向操作数中间的跳转都作为可疑循环拒绝。
- 多个分支汇合时合并抽象值；栈深度不一致直接拒绝。
- 抽象值跟踪栈相对来源和常量偏移。`DW_OP_deref`、`deref_size`、
  `xderef`、`xderef_size` 及 typed deref 只允许访问由
  `rsp`/`rbp` 或 `DW_OP_call_frame_cfa` 派生、且位于
  `max_stack_address_offset` 有界区间内的地址。
- 地址算术使用 checked signed arithmetic；无法证明为栈地址的
  无条件解引用会立即拒绝。
- `DW_OP_call2/4/ref`、entry-value 嵌套求值和其他可能引入调用、
  递归或无法静态约束的构造按 allowlist 策略拒绝。
- 每个表达式受字节数、指令数、总指令数和抽象栈深度上限约束。

## 默认安全上限

`Limits` 的默认值可用于网关的第一道防线：

| 字段 | 默认值 |
| --- | ---: |
| `max_records` | 65,536 |
| `max_record_bytes` | 64 MiB |
| `max_augmentation_bytes` | 16 KiB |
| `max_cfa_instructions` | 2,000,000 |
| `max_state_depth` | 64 |
| `max_expression_bytes` | 64 KiB |
| `max_expression_instructions` | 4,096 |
| `max_expression_stack` | 256 |
| `max_total_expression_instructions` | 2,000,000 |
| `max_stack_address_offset` | 16 MiB |

所有上限均可通过 `Limits` 按部署环境收紧。

## 平台约定

- 目标 ABI 为 ELF64 x86-64，多字节整数按小端读取。
- PC-relative 值以调用方传入节的字节地址为基址计算。若需要绝对加载
  地址，调用方应使用已重定位的节内容；库本身不执行重定位。
- 库只做静态字节码审计，不映射、加载或执行被检查的共享库。

## 单元测试

`tests/test_ehframe_audit.cpp` 包含：

- 由 Clang 为 x86-64 ELF 生成的真实 `.eh_frame` 字节流；
- GCC 风格的 `zPLR`/LSDA 与 `zR` 布局；
- CIE Version 1 和 3、64 位 Extended Length；
- 伪造/越界/指向记录中部的 `CIE_pointer`；
- 10 字节以上及高位溢出的 ULEB128/SLEB128；
- `restore_state` 下溢、非法 CFA 寄存器、负偏移乘法回绕；
- `DW_OP_skip` 与 `DW_OP_bra` 回边死循环；
- 表达式栈下溢、上溢、指令上限、非法分支目标；
- 非栈地址 `DW_OP_deref` 与合法的栈相对 deref；
- PC begin/range 64 位回绕、长度越界和截断 Extended Length；
- 5,000 次确定性字节变异，配合 ASan/UBSan 做越界与未定义行为检查。
