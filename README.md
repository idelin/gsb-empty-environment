# x86seg

`x86seg` 是一个零外部依赖、仅使用 C++17 标准库的 x86
保护模式分段与特权裁决库。它面向固件模拟器和系统级微架构教学宿主，
不执行指令，只对描述符、选择子、栈切换和端口 I/O 权限做架构级判定。

## 能力

- 解码 16 位段选择子：13 位索引、TI（GDT/LDT）、2 位 RPL。
- 解码 8 字节 legacy 描述符和 16 字节 IA-32e 描述符：
  base、20 位 limit + G 粒度、D/B、L、S、Type、DPL、P、AVL。
- 解码 legacy/IA-32e call gate、interrupt gate、trap gate、TSS/LDT
  系统描述符；16 字节 IDT 入口的高 32 位 offset 位于第二个 qword 的
  低 32 位。
- 段加载、远跳转、远调用和 call gate 的 CPL/RPL/DPL 检查。
- 一致性代码段、非一致性代码段和 expand-down 数据段有效区间检查。
- call gate 提权时的 TSS `SSn:ESPn` 校验、栈容量和参数复制边界校验。
- 64 位模式目标入口的 canonical 地址检查。
- `EFLAGS.IOPL` + TSS I/O permission bitmap（IOPB）逐端口检查，
  包括跨字节范围、16 位端口号回绕和缺失位图字节默认拒绝。
- 32 位模式线性地址截断。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

公开头文件：

```cpp
#include <x86seg/x86seg.hpp>
// 或
#include <x86seg.hpp>
```

库目标名为 `x86seg`，测试可执行文件为 `x86seg_tests`。

## 最小使用示例

```cpp
#include <x86seg/x86seg.hpp>
#include <vector>

using namespace x86seg;

SegmentEngine engine(CpuMode::Protected32);
std::vector<std::uint8_t> gdt_bytes = make_your_gdt_image();

engine.setGdt(DescriptorTable::fromBytes(std::move(gdt_bytes), 8));

MachineState state;
state.cpl = 3;
state.ss  = 0x23;   // user data
state.esp = 0x1000;

const Selector kernel_data = 0x10;  // index 2, RPL 0
SegmentLoad result = engine.loadDataSegment(state, kernel_data);
if (!result.ok) {
    // result.fault 说明拒绝原因
}
```

`DescriptorTable::limit` 与 x86 GDTR/LDTR/IDTR 一致，表示最后一个
字节的偏移（表长减一）。GDT/LDT 的 `entry_size` 通常为 8；64 位 IDT
的 `entry_size` 为 16。64 位模式下 GDT/LDT 中的 16 字节系统描述符
（LDT/TSS）会自动占用两个 8 字节槽并按高 32 位扩展 base。

## 关键 API

- `decodeSelector` / `decodeDescriptor`：无状态原始解码。
- `SegmentEngine::fetchGdt` / `fetchLdt` / `fetchIdt`：表限检查后取描述符。
- `loadSegment` / `loadDataSegment` / `loadStackSegment` /
  `loadCodeSegment`：段加载权限与有效区间裁决。
- `farJump` / `farCall`：直接代码段转移；`farCall` 也可分派 call gate。
- `callGate`：显式 call gate 提权、栈切换、参数复制裁决。
- `checkIoAccess` / `checkIoBitmap`：IOPL 与 IOPB 端口权限裁决。
- `linearize` / `offsetInSegment`：有效偏移与 32 位线性地址截断。
- `isCanonical`：64 位 canonical 入口检查。

所有裁决返回 `ok` 与 `Fault`，失败不会抛异常；`faultName` 提供可读的
拒绝原因。

## 规则摘要

- 数据段加载：`max(CPL, RPL) <= DPL`；RPL=0 不能伪造高特权访问。
- SS：非空、可写数据段，且 `DPL == RPL == CPL`。
- 非一致性代码直接远跳转/调用：`DPL == CPL` 且
  `RPL <= CPL`，CPL 不变。
- 一致性代码直接远跳转/调用：`DPL <= CPL`，CPL 不变，不能借此提权。
- Call gate：`max(CPL, gate.RPL) <= Gate.DPL` 且
  `target_code.DPL <= CPL`。
- 非一致性目标提权时 `new CPL = target_code.DPL`，切栈并读取
  TSS 的 `SSn/ESPn`；一致性目标不改变 CPL，也不切栈。
- 32 位模式线性地址为 `(base + offset) & 0xFFFFFFFF`。
- 64 位模式下 L=1 代码段的 offset 忽略段限，但必须是 canonical。

## TSS 与 IOPB 约定

`Tss::bytes` 保存原始 TSS 镜像，`Tss::limit` 保存 TSS 描述符的段限
（最后一个字节偏移）。`format` 选择 16/32/64 位布局：

- 32 位 TSS：ESP0/SS0 位于 `0x04/0x08`，IOPB base 位于 `0x64`。
- 64 位 TSS：RSP0 位于 `0x04`，IOPB base 位于 `0x66`。
- 16 位 TSS 没有 IOPB，相关 I/O 一律要求 IOPL 放行。

IOPB 位为 1 表示禁止；端口 `p` 的位位于
`base + (p >> 3)` 的第 `p & 7` 位。`IN/OUT` 的 1/2/4 字节宽度对应
1/2/4 个连续端口，16 位端口号按 `0xFFFF -> 0x0000` 回绕。IOPB base
等于或超过 TSS 段限、或所需位图字节越界时，裁决直接拒绝。

## 测试覆盖

`tests/test_x86seg.cpp` 覆盖：

- 一致性代码段直接转移和 call gate 语义。
- call gate Gate.DPL / target DPL / TSS 栈 / 参数复制失败。
- expand-down 数据段上下边界与 32 位地址截断。
- 伪造 RPL、非门指令降权、64 位非 canonical 入口。
- IOPL 旁路、跨字节 IOPB、`0xFFFF` 32 位访问回绕、缺失位图字节。
- 8/16 字节描述符、legacy/IA-32e IDT 解码。
