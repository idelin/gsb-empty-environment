# pku_audit：Intel MPK/PKU 进程内隔离审计库

面向多租户浏览器与高密度插件运行时的可嵌入 C++17 核验库。在装载插件
代码段并切换隔离域之前，对以下三类对象做全量隔离审计：

- 进程 VMA 列表与保护键（`pkey 0..15`）绑定；
- 32 位 `PKRU` 权限位图（每键 `AD`/`WD` 两位）；
- 原始 x86-64 可执行段字节流。

零外部依赖，仅使用 C++17 标准库；头文件内联实现 + 一个静态库编译单元，
按 `-std=c++17 -Wall -Wextra -Wconversion -Werror`（另加 `-Wpedantic
-Wshadow -Wsign-conversion`）零告警编译，并通过 ASan/UBSan。

## 目录结构

- `include/pku_audit/`：全部公共头文件，可单独作为 header-only 库使用。
  - `common.hpp`：`AuditReport`、`Finding`、错误码常量与位图工具；
  - `pkru.hpp`：`PkruRegister`，封装 AD/WD 位读写与可读/可写判定；
  - `vma_audit.hpp`：`auditVmaTable` VMA 与 pkey 绑定审计；
  - `code_scanner.hpp`：`scanExecutableBytes` 逐字节扫描与段审计；
  - `trampoline.hpp`：`auditTrampoline` 信任跳板结构化解码；
  - `state_machine.hpp`：域切换、线程启动、`sigaltstack` 状态机审计；
  - `pku_audit.hpp`：聚合头。
- `src/pku_audit.cpp`：非内联接口实现，编译为 `libpku_audit.a`。
- `tests/`：21 个单元测试、61 项断言（双编译单元，验证 ODR 安全）。
- `examples/audit_example.cpp`：端到端调用示例。

## 构建与测试

Make：

```sh
make AR=/Library/Developer/CommandLineTools/usr/bin/ar test
```

CMake：

```sh
cmake -S . -B build-out \
      -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
      -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
cmake --build build-out
ctest --test-dir build-out --output-on-failure
```

集成时既可链接静态库，也可直接 `#include "pku_audit/pku_audit.hpp"`
（除 `libraryVersion()` 外全部为 `inline`）。

## 审计策略

### 1. VMA 与保护键绑定（`auditVmaTable`）

- 拒绝空区间与 64 位地址回绕（`end <= start`，含 `0xFFFF...F000`
  回绕到低地址的场景），错误码 `VMA-WRAP`；
- 拒绝起止边界未按 4 KiB 对齐的 VMA，错误码 `VMA-ALIGN`；
- 密钥/敏感数据区（`kKeyMaterial`、`kSensitiveData`）必须绑定非零
  专用 pkey：无键报 `VMA-SENSITIVE-NO-PKEY`，落入默认键 0 报
  `VMA-SENSITIVE-PKEY0`；pkey 超出 `0..15` 报 `VMA-PKEY-RANGE`；
- 敏感页与不可信代码/栈（`kUntrustedCode`、`kUntrustedStack`）重叠
  同一 4 KiB 页报 `VMA-PAGE-SHARE`；
- 敏感区与不可信区共用同一 pkey 报 `VMA-PKEY-SHARE`。

### 2. 可执行段逐字节扫描（`scanExecutableBytes` / `auditExecutableSegment`）

扫描器对每个字节偏移做匹配（而非线性指令解码），因此藏在其他指令
立即数中的 `0F 01 EF` 也会在错位偏移上被命中：

| 字节模式 | 指令 | 命中码 |
| --- | --- | --- |
| `0F 01 EF` | `WRPKRU` | `SCAN-WRPKRU` |
| `0F 01 EE` | `RDPKRU` | `SCAN-RDPKRU` |
| `0F AE /5` | `XRSTOR`（可由 xsave 状态重载 PKRU） | `SCAN-XRSTOR` |
| `0F 01 /3` | `XRSTORS`（可由 xsave 状态重载 PKRU） | `SCAN-XRSTORS` |

- 不可信段中任何命中都是 violation，强制零出现；
- 信任段允许 `WRPKRU`/`RDPKRU`（仅记录 info），但 `XRSTOR`/`XRSTORS`
  依旧是 violation；
- 对寄存器形式（`mod=11`）的无效编码同样 fail-closed 标记。

### 3. 信任跳板解码（`auditTrampoline`）

采用白名单迷你解码器，只接受显式支持的指令；任何白名单外指令都会令
寄存器状态失效并产生 `TR-UNKNOWN-INSTR`。对每一条 `WRPKRU` 强制：

- `EAX` 必须处于可证明合法的掩码状态之一：
  - `MOV EAX, imm32`（`B8` 或 `C7 /0`）且立即数覆盖全部受保护键的
    AD/WD 位，否则 `TR-EAX-MASK`；
  - `AND EAX, imm32/imm8`（`25`、`83 /4`）掩码保持受保护位置 1；
  - `TEST/CMP EAX, imm32`（`A9`、`3D`）后紧跟条件跳转（`70..7F` 或
    `0F 80..8F`），跳转目标或落空指令必须是 `UD2`/`HLT`，否则
    `TR-EAX-CHECK`；
  - 无任何合法来源报 `TR-EAX-UNVALIDATED`；
- `ECX` 与 `EDX` 必须在最近一次写入后通过零自反（`XOR/SUB r,r`）或
  零立即数 `MOV` 清零，否则分别报 `TR-ECX-NONZERO`/`TR-EDX-NONZERO`；
- 跳板内出现 `XRSTOR`/`XRSTORS` 直接报 `TR-XRSTOR(S)`；
- 不含任何 `WRPKRU` 报 `TR-NO-WRPKRU`。

### 4. 域切换状态机（`auditStateMachine` 等）

- 进入不可信域的每次切换，所有受保护 pkey 必须 `AD=1` 且 `WD=1`：
  缺 AD 报 `SM-AD-MISS`（密钥仍可读，对应“仅置 WD=1”的读泄漏），
  缺 WD 报 `SM-WD-MISS`；
- 新线程初始 PKRU 必须对受保护键全禁；继承父域写权限或 `WD=0` 报
  `SM-CHILD-WRITE-LEAK`，缺 AD 报 `SM-CHILD-AD-MISS`；
- `sigaltstack` 上的信号处理 PKRU 同样要求全禁，违反报
  `SM-SIG-AD-MISS` / `SM-SIG-WRITE-LEAK`；
- 受保护键列表包含 0 或越界值报 `SM-PROTECTED-PKEY0`。

## 单元测试覆盖

`tests/test_pku_audit.cpp` 包含 21 个测试、61 项断言，覆盖任务要求的
全部场景：合规 PKU 跳板（立即数 / TEST+Jcc / near Jcc / `C7 /0`）、
指令中段隐藏 `0F 01 EF` gadget、`XRSTOR` 与 `XRSTORS` 隐式绕过、
仅置 `WD=1` 的密钥读泄漏、敏感页落入 pkey 0，以及页共享、pkey 共享、
地址回绕、未对齐、线程与信号栈写权限泄漏等边界。
