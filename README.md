# ARM64 SVE/SME 调度安全验证库

`arm64_sve_sme_guard` 是一个可嵌入内核、Hypervisor 或安全审计工具的
C++17 静态库。它只依赖 C++ 标准库，提供：

- `CPACR_EL1`、`CPTR_EL2`、`ZCR_EL1/2`、`SMCR_EL1/2`、`SVCR`
  的按位解析和保留位检查。
- SVE/SME 向量长度、Streaming Vector Length、EL1/EL2 上限关系、
  `FA64`/`EZT0` 能力检查。
- 每个物理 CPU 的寄存器所有权、脏数据区间和懒切换轨迹模型。
- 跨任务/跨 vCPU 的寄存器泄漏检测，以及精确到事件序号、CPU、任务、
  寄存器类别和位范围的诊断。

所有公开接口位于 `include/arm64/sve_sme_guard.hpp`，主要命名空间为
`arm64::sve_sme`。

## 寄存器编码

库按以下架构字段解析寄存器：

| 寄存器 | 字段 |
| --- | --- |
| `CPACR_EL1` | `FPEN[21:20]`、`ZEN[17:16]`、`SMEN[25:24]`、`ESM[27]`、`TTA[28]` |
| `CPTR_EL2` | `TZ[8]`、`TFP[10]`、`TSM[12]`、`TTA[20]`、`SMEN[25:24]` |
| `ZCR_EL1` / `ZCR_EL2` | `LEN[3:0]`，`VL = (LEN + 1) * 16` 字节 |
| `SMCR_EL1` / `SMCR_EL2` | `LEN[3:0]`、`FA64[31]`、`EZT0[30]` |
| `SVCR` | `SM[0]`、`ZA[1]` |

`FPEN`、`ZEN`、`SMEN` 都使用 2 bit 陷阱编码，其中 bit 0 表示 EL0
放行，bit 1 表示 EL1 放行。例如 `0b00` 同时陷阱 EL0/EL1，`0b11` 同时
放行 EL0/EL1。

默认硬件配置接受 `16/32/64/128/256` 字节的 2 的幂次向量长度。可通过
`VectorLengthPolicy` 修改 `max_bytes`、允许的 `LEN` 编码集合和是否只接受
2 的幂次长度。默认限制保证 `ZCR_EL1.LEN <= ZCR_EL2.LEN`，并同样检查
`SMCR_EL1.LEN <= SMCR_EL2.LEN`。

## 快速使用

```cpp
#include "arm64/sve_sme_guard.hpp"

using namespace arm64::sve_sme;

ControlWords control{};
control.zcr_el1 = 0x3;   // 64-byte VL
control.zcr_el2 = 0x3;
control.smcr_el1 = 0x3;
control.smcr_el2 = 0x3;
// FPEN/ZEN/SMEN 默认都是 0b00，即 EL0/EL1 均陷阱。

ContextSwitchAuditor auditor;

// 任务 100 上核。
auditor.process(Event::switch_task(0, 100, control));

// 模拟恢复任务 100 的完整向量状态；该状态被标记为硬件中的脏数据。
auditor.process(Event::load_state(0, 100, kAllVectorState));

// 切到任务 200，控制寄存器仍将访问陷阱住，因此允许懒切换。
auditor.process(Event::switch_task(0, 200, control));

// 陷阱处理后保存任务 100 的状态，并清零硬件。
auditor.process(Event::save_state(0, 200, kAllVectorState, true));

// 此时才放行 FP/SVE/SME 访问。
ControlWords released = control;
released.cpacr_el1 =
    (0x3ULL << 20U) | (0x3ULL << 16U) | (0x3ULL << 24U);
Event exit = Event::syscall_exit(0, 200);
exit.control = released;
exit.supplies_control = true;
auditor.process(exit);
```

若最终 `auditor.diagnostics()` 为空，则整个轨迹没有发现本库覆盖的泄漏
条件。每个 `process()` 返回本次事件新增的诊断，诊断也会累积在审计器中。

## 事件模型

事件序号由审计器自动分配，从 1 开始，`Diagnostic::event_index` 即对应
触发诊断的事件。

- `SWITCH_TASK`：把指定任务调度到 CPU。若硬件中仍有其他任务的脏
  `V/Z/P/ZA/ZT0` 数据，且当前特权级对应的访问陷阱没有生效，立即报告
  跨租户暴露。
- `LOAD_STATE`：用指定掩码标记当前任务已装入硬件，并建立脏数据归属。
- `SAVE_STATE`：保存当前硬件中脏区间的所有者上下文。脏区间不会自动
  清除，除非 `clear_after_save == true` 或随后执行 `ZERO_STATE`。
- `ZERO_STATE`：清零指定寄存器类别。可用 `clear_range` 传入一个显式
  位范围，例如清除缩窄 `ZCR_EL1.LEN` 后不再可见的旧高位的残留。
- `EXECVE`：检查执行新映像前是否仍有任一向量寄存器类别的残留，特别是
  `ZA` 矩阵。
- `SMSTART` / `SMSTOP`：修改 `SVCR.SM`。若跨任务残留的 `Z/P` 数据未清零，
  报告 `StreamingTransitionResidue`。
- `SYSCALL_ENTRY` / `SYSCALL_EXIT`：可选携带新的控制寄存器快照，并在
  返回前重新审计访问权限。

`Event::level` 指定被调度上下文观察寄存器时所在的特权级。任务通常使用
`ExecutionLevel::El0`，虚拟机内核/vCPU 可使用 `ExecutionLevel::El1`；
此时陷阱判断会使用两比特编码中的 EL1 位，或 `CPTR_EL2.TZ/TSM/TFP`。

## 诊断信息

`Diagnostic` 包含：

- `event_index`：1 基事件序号。
- `cpu_id`、`task_id`、`owner_task_id`：涉事 CPU、执行上下文和脏数据所有者。
- `register_name`、`register_class`：控制寄存器或寄存器类别。
- `bits`：闭区间位范围。
- `message`：人类可读描述。

位范围的约定：

- `FpSimd`：`[0..127]`。
- `SveZHigh`：`[128..VL*8-1]`，例如 64 字节 VL 为 `[128..511]`。
- `SvePredicate`：谓词寄存器中按 lane 计的逻辑位范围 `[0..VL-1]`。
- `SmeZa`：`[0..(SVL*8)^2-1]`，例如 64 字节 SVL 为
  `[0..262143]`。
- `SmeZt0`：`[0..511]`。

主要违例码：

| 违例码 | 含义 |
| --- | --- |
| `ReservedBitsNonzero` | 控制寄存器保留位非零 |
| `InvalidVectorLengthEncoding` | `LEN` 超出硬件支持集合 |
| `VectorLengthExceedsEl2` | `ZCR_EL1` 超过 `ZCR_EL2` 上限 |
| `StreamingLengthExceedsEl2` | `SMCR_EL1` 超过 `SMCR_EL2` 上限 |
| `CrossTenantRegisterExposure` | 未置陷阱时其他任务的脏寄存器可访问 |
| `PartialSveHighExposure` | 只保存了低 128 位，SVE 高位仍可被读取 |
| `ZcrRegrowWithoutClear` | 缩窄 VL 后放大，新暴露的高位仍含旧数据 |
| `StreamingTransitionResidue` | SMSTART/SMSTOP 时仍有其他任务的 Z/P 残留 |
| `ExecveResidualState` | `execve` 后旧 ZA 或其他向量状态仍驻留硬件 |

## 构建与测试

```sh
cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=/Library/Developer/CommandLineTools/usr/bin/clang++
cmake --build build
ctest --test-dir build --output-on-failure
```

静态库和测试目标都使用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

测试覆盖合法懒切换、直接未置陷阱切换、仅保存低 128 位、`execve` 残留
`ZA`、非法 `ZCR_EL1`/`ZCR_EL2` 上限、保留位和 Streaming Mode 残留等
攻防场景。
