# ARC v2 MPU / SecureShield 隔离策略验证库

面向物联网安全芯片固件验证宿主的**纯标准库 C++17** 进程内隔离策略校验库，
用于对 Synopsys DesignWare ARC v2（ARC EM/HS）处理器的 Memory Protection Unit
与 SecureShield 双安全态（Secure / Normal）隔离配置做寄存器解析与策略裁决。
仅依赖 C++17 标准库，无第三方依赖；自带零依赖单元测试与宿主集成示例。
原始任务规格见 `TASK_PROMPT.md`。

## 能力范围

- 解析最多 16 组区域寄存器 `MPU_RDB0–15` / `MPU_RDP0–15`，以及
  `MPU_EN` 背景权限寄存器与 `AUX_SEC_STAT`（AUX `0x09`）安全状态寄存器。
- 校验每条区域：尺寸编码合法（2 的幂，32 B–4 GiB）、基址 32 字节对齐、
  相对区域尺寸的自然对齐、地址区间不越界；任何**已启用**区域非法即 fail-closed。
- 多区域重叠时严格按 ARC v2 规则取**最小区域编号优先**裁决，并回传命中编号链。
- 无区域命中时仅按 `MPU_EN` 背景六位权限 `KR/KW/KE/UR/UW/UE` 放行。
- SecureShield 不变量：`SSC=0`（普通态）访问任何 `S=1` 区域一律拒绝；
  普通态不得直接改写 `AUX_SEC_STAT`。
- 普通态→安全态跨域调用只允许命中**显式注册的安全入口网关地址**；
  阻断普通态跳转安全代码段中段、奇数（未对齐）跳转目标，以及
  借非对齐多字节读写跨越安全区边界。
- 提供无状态裁决引擎 `MpuPolicy` 与带 `SSC` 状态/事件日志的 `SecureShieldMonitor`，
  以及一次性宿主辅助函数 `verifyAccess` / `verifyControlTransfer`。

## 寄存器位模型

库内 `arc::secure_shield::reg` 常量与下述编码一一对应（宿主验证模型）：

| 寄存器 | 位 | 含义 |
| --- | --- | --- |
| `MPU_RDBn` | `bit0 E` | 区域有效位 |
| `MPU_RDBn` | `bits[31:1]` | 尝试写入的基址（可编程基址低 5 位为 0） |
| `MPU_RDPn` | `bits[4:0]` | 尺寸码 `code = log2(size) - 5`，合法 `0..27`（32 B→4 GiB），`28..31` 保留非法 |
| `MPU_RDPn` | `bit5/6/7` | `KR / KW / KE` 内核读/写/执行 |
| `MPU_RDPn` | `bit8/9/10` | `UR / UW / UE` 用户读/写/执行 |
| `MPU_RDPn` | `bit11` | `S` 安全属性（SecureShield 安全区域） |
| `MPU_EN` | `bit0` | `EN` MPU 总使能 |
| `MPU_EN` | `bits[6:1]` | 背景权限，按 `KR/KW/KE/UR/UW/UE` 紧凑打包 |
| `AUX_SEC_STAT` | `bit0` | `SSC` 安全态标志（1=Secure，0=Normal） |
| `AUX_SEC_STAT` | `bit1/2` | `NSRT / NSRU` 普通态返回陷阱/控制 |
| `AUX_SEC_STAT` | `bit3/4/5` | `IRM / SUE / NIC` 中断模式与安全/普通中断控制位 |

结构化接口 `Region` / `PermissionBits` / `SecureStat` 与原始字解码互为编解码；
测试与示例同时演示两条路径。位布局依据 ARC v2 MPU / SecureShield 公开定义
（RDP 权限位位于 `bits 5..10`、`S` 位于 bit 11；`AUX_SEC_STAT` 位于 AUX `0x09`）。

## 构建与测试

```bash
cmake -S . -B build -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行：
./build/arc_mpu_tests        # 26 个用例 / 209 项断言
./build/arc_mpu_example      # 宿主进程内集成演示（退出码 0 表示全部预期匹配）
```

若宿主的 `/usr/bin/ar` 是未选择开发者目录的 xcode-select 垫片，
`CMakeLists.txt` 会自动改用与检测到的编译器同目录的 CommandLineTools `ar/ranlib`。

## 快速使用

```cpp
#include "arc/secure_shield.hpp"
using namespace arc::secure_shield;

RegisterImage image;                 // 从目标寄存器快照填充
image.region_count = 4;
image.rdb[0] = (0x00000000u & reg::RDB_BASE_MASK) | reg::RDB_ENABLE;
image.rdp[0] = static_cast<std::uint32_t>(
                   encodeSizeCode(0x100000).value()) |
               PermissionBits::userAll().toRdpBits();
image.mpu_en = reg::MPU_EN_ENABLE |
               PermissionBits{false, false, false, true, false, false}.toMpuEnBits();

ConfigReport report = parseRegisterImage(image);
if (!report.ok()) { /* 逐条 ConfigIssue 审计 */ }

MpuPolicy policy(std::move(report));
policy.registerGateway(Gateway{0x10000000, 0x10000000, "secure_reset"});

AccessRequest req{0x10001000, 1, AccessKind::Read, Privilege::User,
                  SecurityState::Normal};
Decision decision = policy.checkAccess(req); // allowed / reason / winner_region ...
```

有状态宿主监控（自动维护 `SSC` 与事件日志）：

```cpp
SecureShieldMonitor monitor(parseRegisterImage(image));
monitor.registerGateway(Gateway{0x10000000, 0x10000000, "secure_reset"});
monitor.access(0x20000100, 4, AccessKind::Write, Privilege::User); // 普通态写安全数据 -> 拒绝
monitor.jump(0x10001000, Privilege::User);                        // 安全段中段跳转 -> 拒绝
monitor.callGateway(0x10000000, Privilege::User);                  // 注册网关 -> SSC 置 1
monitor.writeSecStat(reg::SEC_STAT_SSC, Privilege::Kernel);        // 普通态直写 -> 拒绝
```

## 裁决语义要点

- **最小编号优先**：`covering_regions` 按编号升序，`winner_region` 为最小编号；
  权限判定使用获胜区域，安全不变量同时扫描全部命中的 `S=1` 区域。
- **跨度感知**：多字节访问 `[addr, addr+width)` 在所有区域边界处切分逐段裁决；
  普通态下非对齐（`addr % width != 0`）访问的跨度若严格包含某 `S=1` 区域边界，
  直接判 `UnalignedBoundaryCrossing`。
- **网关模型**：普通态控制转移目标等于已注册网关地址时放行并标记
  `cross_domain_transition`；目标落在 `S=1` 区域但非网关则判
  `SecureMidSegmentJump`；奇数目标判 `InstructionAlignment`。
  网关位于普通内存时仍校验调用方执行权限；网关位于安全段时以显式注册作为入口授权。
- **状态寄存器写保护**：`SecureShieldMonitor::writeSecStat` 在 `SSC=0` 时一律拒绝；
  安全态写入生效；清除 `SSC` 且 `NSRT=1` 时按返回陷阱拦截（`ReturnTrap`）。
- **隔离审计**：`MpuPolicy::auditOverlaps()` 列出所有启用区域重叠，
  对涉及安全属性的重叠给出复核提示。

## 测试覆盖对照

| 任务要求 | 测试文件 / 用例 |
| --- | --- |
| 最小编号优先级 | `tests/test_priority.cpp`：低编号覆盖高编号、低编号放行/拒绝、16 区与边界回退、原始寄存器快照 |
| 非对齐基址拒收 | `tests/test_alignment.cpp`：32B 不对齐（结构化 + 原始 RDB）、32B 对齐但非尺寸自然对齐、尺寸码 28 保留、非 2 幂/越界尺寸、超过 16 区、fail-closed |
| 跨域非法跳转 | `tests/test_cross_domain.cpp`：安全段中段/基址无网关拒绝、奇数目标、注册网关切换 SSC、普通态 trampoline 网关、直写 `AUX_SEC_STAT` 拒绝、NSRT 返回陷阱、非对齐越界读写 |
| 背景区权限边界 | `tests/test_background.cpp`：内核/用户六位边界、UR-only 写/执行拒绝、区域命中优先于背景、区末地址回退、`MPU_EN` 编解码、共享外设窗口与事件日志 |
| 附加覆盖 | `tests/test_secstat_audit.cpp`：`AUX_SEC_STAT` 全位解码、安全重叠审计、监控事件日志 |

## 目录结构

```
include/arc/secure_shield.hpp   公共 API（寄存器常量、类型、MpuPolicy、SecureShieldMonitor）
src/secure_shield.cpp           解码 / 校验 / 裁决 / 状态机实现
tests/                          零依赖测试框架、运行器与 6 个测试翻译单元
examples/host_integration.cpp    宿主进程内集成演示（同时是 CTest 冒烟用例）
CMakeLists.txt                  静态库 arc_secure_shield + arc_mpu_tests + arc_mpu_example + CTest
```

## 集成到宿主

库目标为静态库 `arc_secure_shield`，公开头文件位于 `include/`。
宿主可用 `target_link_libraries(<host> PRIVATE arc_secure_shield)`（同一 CMake 工程），
或直接将 `include/` 加入包含路径并编译 `src/secure_shield.cpp`。
安装规则提供 `cmake --install`（`libarc_secure_shield.a` 与 `arc/secure_shield.hpp`）。
