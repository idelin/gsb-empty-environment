# KT11-C C++17 MMU State Machine

纯 C++17 标准库实现的 DEC PDP-11/70 KT11-C 内存管理单元状态机，可直接嵌入 PDP-11 仿真器。模型覆盖 Kernel、Supervisor、User 三态，每态包含 I/D 两组、每组 8 对 `PAR/PDR`，共 48 对活跃页寄存器，并提供取指、字节/字访存、`MFPI/MTPI`（以及分裂 I/D 下的 `MFPD/MTPD`）入口。

## 文件

- `include/kt11c/kt11c.hpp`：公共接口、寄存器位常量、翻译结果与总线接口。
- `src/kt11c.cpp`：寄存器状态、边界检查、ACF 门禁、`MMR0` 冻结和小端访存实现。
- `tests/test_kt11c.cpp`：零依赖单元测试，通过 CTest 运行。
- `examples/quickstart.cpp`：可编译运行的嵌入调用示例。
- `CMakeLists.txt`：构建 `kt11c` 静态库、`kt11c_tests` 和 `kt11c_quickstart`。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接严格编译测试：

```sh
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -Iinclude \
  tests/test_kt11c.cpp src/kt11c.cpp -o kt11c_tests
./kt11c_tests
```

当前测试包含 293 项断言，覆盖 `ED` 正/逆向边界、三态 I/D 分离、ACF 与只读保护、`MMR0` 冻结、寄存器写特权、`MFPI/MTPI` 的 `PSW.PreviousMode` 鉴权、16 位回绕和 8 KiB 跨页拦截、小端序及 22 位物理地址。

## 地址映射

PDP-11 虚址按硬件方式拆分：

```text
APF    = (va >> 13) & 0x07   // 8 个 8 KiB 页
BN     = (va >> 6)  & 0x7F   // 页内 128 个 64 字节块
offset =  va        & 0x3F   // 块内字节偏移

physical = ((PAR[mode][space][APF] + BN) << 6 | offset) & 0x3FFFFF
```

`PAR` 是 16 位、以 64 字节块为单位的基址；`MMR3[4]=1` 时使用完整 22 位物理地址掩码。`MMR0[0]=0` 时模型按 MMU 禁用处理，虚址零扩展后直接作为物理地址。

## 寄存器位定义

`MMR0`：

| 位 | 常量 | 含义 |
|---:|---|---|
| 15 | `MMR0_ABORT` | 非驻留/禁访/地址边界中止 |
| 14 | `MMR0_PAGE_LENGTH` | 页长或 `ED` 边界违例 |
| 13 | `MMR0_READ_ONLY` | 写只读页 |
| 0 | `MMR0_ENABLE` | MMU 启用 |

`MMR3`：

| 位 | 常量 | 含义 |
|---:|---|---|
| 0 | `MMR3_D_SPACE_USER` | User 态启用 D 空间寄存器 |
| 1 | `MMR3_D_SPACE_SUPERVISOR` | Supervisor 态启用 D 空间寄存器 |
| 2 | `MMR3_D_SPACE_KERNEL` | Kernel 态启用 D 空间寄存器 |
| 3 | `MMR3_RESERVED_BIT3` | 保留，写时屏蔽 |
| 4 | `MMR3_22BIT_MAP` | 22 位映射模式 |
| 5 | `MMR3_UNIBUS_MAP` | Unibus map 状态位；本核心只保存，不实现外设映射 |

`PDR` 使用 KT11-C/KT11 家族的原始位布局：

| 位 | 字段 |
|---:|---|
| 2:0 | `ACF` |
| 3 | `ED` 逆向栈方向 |
| 5:4 | 保留 |
| 6 | `W` Written-Into 状态；成功写后由状态机置位 |
| 7 | `A` Accessed 状态位常量 |
| 14:8 | `PLF`，7 位块长边界 |

可直接使用 `PdrConfig` 与 `encodePdr/decodePdr`，避免手工拼位。例如 `PLF=127、ACF=6` 的普通读写 PDR 原始值是八进制 `077406`（`0x7F06`）。

## 保护规则

- `ED=0`：合法块号满足 `BN <= PLF`；超出立即置 `MMR0[14]`。
- `ED=1`：逆向栈合法块号满足 `BN >= PLF`；落入低地址空洞立即置 `MMR0[14]`。
- 取指始终选择 I 空间。
- 数据读/写在当前态 `MMR3` D 空间使能时选择 D 空间；否则回落到 I 空间。
- 按本任务规定的 ACF 中止矩阵：
  - `ACF=0/3/7`：读、取指、写均中止并置 `MMR0[15]`。
  - `ACF=1/2`：读和取指允许；写中止并置 `MMR0[13]`。
  - `ACF=4/5/6`：读、取指、写均允许。
- `MMR0[15:13]` 任一位置位后故障锁存；清除前的后续故障只增加 `suppressedFaultCount()`，不会覆盖 `MMR0` 与 `MMR2`。Kernel 可调用 `clearFaults(Mode::Kernel)`，或向 `MMR0` 写入 `0`/仅含 `MMR0_ENABLE` 的值来清锁。
- 所有 `PAR/PDR/MMR` 写接口都要求 `caller == Mode::Kernel`；User 和 Supervisor 写寄存器返回 `false` 且状态不变。
- 16 位字访问在翻译和总线访问前检查原子范围：`va=0xFFFF` 的回绕字访问、以及两个字节端点跨越 `8 KiB` 页边界的字访问均以 `Fault::AddressBoundary` 中止，且不发起任何总线字节访问。

真实 KT11-C 的部分 ACF 编码还包含“完成后陷阱”语义；本状态机按题目要求实现立即中止矩阵，不模拟指令完成后的 MM 陷阱时序。

## 嵌入示例

```cpp
#include <cstdio>

#include "kt11c/kt11c.hpp"

using namespace kt11c;

int main() {
  Kt11c mmu;
  mmu.writeMmr0(Mode::Kernel, MMR0_ENABLE);
  mmu.writeMmr3(Mode::Kernel, MMR3_22BIT_MAP | MMR3_D_SPACE_USER);

  mmu.configurePage(Mode::Kernel, Mode::User, Space::Instruction, 0,
                    /*PAR*/ 0x1000, /*PLF*/ 127,
                    /*ED*/ false, /*ACF*/ 6);

  FlatMemory memory;  // 仿真器也可以实现自己的 MemoryBus
  LoadResult fetch = mmu.fetch16(0x0000, Mode::User, memory);
  if (!fetch.ok) {
    std::fprintf(stderr, "MMU fault: MMR0=%04X MMR2=%04X\n",
                 mmu.readMmr0(), mmu.readMmr2());
    mmu.clearFaults(Mode::Kernel);
    return 1;
  }

  // 中断进入 Kernel 后，PSW.PreviousMode=User；MFPI 使用 User I 空间。
  const std::uint16_t psw = makePsw(Mode::Kernel, Mode::User);
  LoadResult from_user = mmu.mfpi(0x0000, psw, memory);
  StoreResult to_user = mmu.mtpi(0x0002, psw, fetch.value, memory);
  return from_user.ok && to_user.ok ? 0 : 1;
}
```

自定义总线只需实现：

```cpp
class MyBus : public kt11c::MemoryBus {
  std::uint8_t readByte(std::uint32_t physical) const override;
  void writeByte(std::uint32_t physical, std::uint8_t value) override;
};
```

CPU 核的典型调用约定是：取指用 `fetch16`；普通数据用 `read8/read16/write8/write16` 并传入 PSW 当前模式；执行 `MFPI/MTPI` 时把完整 PSW 传入 `mfpi/mtpi`，由状态机解码 `PSW[13:12]` 并选择 `PreviousMode` 的 I 空间寄存器。

完整可运行示例由 CMake 构建为 `kt11c_quickstart`：

```sh
cmake --build build --target kt11c_quickstart
./build/kt11c_quickstart
```
