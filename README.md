嵌入式网络转发板卡的轻量级 Hypervisor 在下发内存映射前，需要一个仅用 C++17 标准库实现的 PowerPC Book-E（e500mc）MMU 隔离验证库。库完整建模 MMU 辅助寄存器 MAS0–MAS8 与支持变长页的 TLB1（页大小由 4 位 TSIZE 编码为 4^k KiB，覆盖 4 KiB 至 4 GiB），每条表项包含有效位 V、失效保护位 IPROT、逻辑分区号 LPID、客体状态位 TGS、地址空间位 TS、进程标识 TID、有效页号 EPN、真实页号 RPN 以及用户/监管六位权限（UX/SX/UW/SW/UR/SR）。写入或校验 TLB1 时，库必须检查 EPN 与 RPN 按 TSIZE 对齐、拒绝同一 (LPID, TGS, TS, TID) 空间下存在地址区间重叠的多命中条目（按硬件语义报 Machine Check 冲突），并在执行客体或监管态 TLB 失效/覆写指令时保护 IPROT=1 的常驻表项不被驱逐。针对外部 PID 访存指令（依据 EPLC/EPSC 寄存器指定的 EPR、EAS、EGS、ELPID、EPID），裁决器须阻止用户态（MSR.PR=1）或客体态（MSR.GS=1）通过伪造 EPR=0 或 EGS=0 跨界读写监管态或超管物理内存。随库附带单元测试，验证变长页对齐、多命中拦截、IPROT 抗驱逐与 EPLC 越权阻断。

## 交付内容

- `include/gsb/booke_mmu.hpp`：公开 C++17 API、寄存器位域常量、TLB1 表项和裁决器类型。
- `src/booke_mmu.cpp`：MAS0–MAS8 编解码、TLB1 校验/写入/失效/翻译、IPROT 保护和 EPLC/EPSC 裁决实现。
- `tests/test_booke_mmu.cpp`：零第三方依赖的断言式单元测试，共 207 项检查。
- `CMakeLists.txt`：构建静态库 `booke_mmu` 和测试可执行文件，并注册 CTest。

## TSIZE 页大小编码

库按题目指定的 e500 风格 4 位编码建模：`page_size_KiB = 4^TSIZE`，因此合法码为 `1..11`。

| TSIZE | 页大小 | TSIZE | 页大小 |
|---:|---:|---:|---:|
| 1 | 4 KiB | 7 | 16 MiB |
| 2 | 16 KiB | 8 | 64 MiB |
| 3 | 64 KiB | 9 | 256 MiB |
| 4 | 256 KiB | 10 | 1 GiB |
| 5 | 1 MiB | 11 | 4 GiB |
| 6 | 4 MiB | | |

`Tlb1Entry::epn` 和 `rpn` 保存页起始字节地址；打包 MAS2/MAS3 时分别使用 EPN/RPN 的高 20 位，MAS7 保存 36 位物理地址的高 4 位。对齐检查直接使用 `address % page_size == 0`。

## 关键语义

- `MasRegisters` 保存完整的 `MAS0..MAS8` 九个 32 位字，并提供 MAS0 TLBSEL/ESEL、MAS1 V/IPROT/TID/TS/TSIZE、MAS2 EPN/属性、MAS3 RPN/六位权限/U0–U3、MAS4 默认值、MAS5 搜索 LPID/GS、MAS6 SPID/SAS、MAS7 高 RPN、MAS8 TGS/TLPID 的编解码。
- `Tlb1Controller::write_entry()` 先校验 TSIZE 和 EPN/RPN 对齐，再检查目标槽位的 IPROT，最后扫描同一 `(LPID, TGS, TS, TID)` 空间中的区间重叠。冲突返回 `FaultCode::MachineCheckConflict`，并在 `machine_check()` 中记录两个 ESEL。
- `tlbia()`、`tlbilx_context()`、`tlbivax()` 和 `tlbwe()` 路径都会保留 `IPROT=1` 的表项；直接覆写受保护 ESEL 返回 `FaultCode::IprotProtected`，且原表项不变。
- EPLC/EPSC 使用已核对的位域：`EPR=bit31`、`EAS=bit30`、`EGS=bit29`、`ELPID=bits[23:16]`、`EPID=bits[13:0]`。
- 外部 PID 裁决先执行凭据防伪造检查：`MSR.PR=1 && EPR=0` 返回 `ExternalEprForgery`；`MSR.GS=1 && EGS=0` 返回 `ExternalEgsForgery`。通过后才用 EPC 字段组成 `(ELPID, EGS, EAS, EPID)` 上下文查 TLB，并按 `EPR` 选择用户六位权限或监管六位权限。

## 构建与测试

使用 CMake：

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接用 Clang 编译，不需要 CMake 或第三方测试框架：

```sh
clang++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Iinclude \
  src/booke_mmu.cpp tests/test_booke_mmu.cpp -o booke_mmu_tests
./booke_mmu_tests
```

当前环境已验证：CMake/CTest 全部通过；直接编译在 `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror` 下通过；测试还在 AddressSanitizer + UndefinedBehaviorSanitizer 下通过，输出为 `207/207 checks passed`。

## 快速示例

```cpp
#include "gsb/booke_mmu.hpp"

using namespace gsb::booke;

BookeMmu mmu;

Tlb1Entry entry;
entry.tsize = 1;
entry.epn = 0xF0000000ULL;
entry.rpn = 0x80000000ULL;
entry.lpid = 0;
entry.tgs = false;
entry.ts = false;
entry.tid = 0;
entry.permissions.sr = true;
entry.permissions.sw = true;
entry.permissions.sx = true;

MmuStatus write_status = mmu.tlb1().write_entry(0, entry);
if (!write_status.ok()) {
    // write_status.code == FaultCode::MachineCheckConflict /
    // FaultCode::MisalignedEffectivePage / ...
}

MsrState user_cpu = MsrState::from_raw(0x00004000U); // MSR.PR
mmu.external_pid().eplc = ExternalPidContext::from_raw(0x00000000U);

AccessDecision decision = mmu.adjudicate_external_instruction(
    0xF0000000ULL, AccessKind::Load, user_cpu);
// decision.allowed == false
// decision.status.code == FaultCode::ExternalEprForgery
```

该库是下发映射前的静态验证/裁决模型，不依赖操作系统、硬件驱动或第三方库；它模拟寄存器状态和软件管理 TLB 的隔离规则，不执行真实 PowerPC 指令。
