工业嵌入式实时内核安全验证宿主需要嵌入一个供宿主调用、零第三方依赖的 C++17 隔离引擎，用于还原 AVR32（AT32AP7000）处理器的变长页 MMU 与 HMATRIX 多层主从总线矩阵防护逻辑。引擎从大端序原始寄存器字节流解析控制寄存器 MMUCR（含使能位 E、分段模式位 S、共享模式位 M）、32 项指令/数据 TLB（由 TLBEHI 的 VPN/V/I/ASID 与 TLBELO 的 PFN/C/G/B/AP[2:0]/SZ[1:0]/D/W 组成）以及 HMATRIX 主从配置寄存器（MCFG、SCFG、PRAS 与受保护 SFR 锁位）。地址转换须严格校验 4 档页长（1 KiB、4 KiB、64 KiB、1 MiB）的 VPN/PFN 自然对齐，按 3 位 AP 编码与当前特权模式（Application 与 Supervisor）联合裁决读写执行权限，并在分段模式（MMUCR.S=1）下阻断应用态访问 P1 至 P4 特权物理直映段。写表与访存路径须检测同一有效地址与 ASID（含全局位 G=1）下混合页长条目的多命中冲突故障、拆段核验跨页非对齐访问与 32 位地址回绕，并拦截非特权主控经 HMATRIX 篡改已锁定从设备路由或越权写只读从机。交付源码与单元测试，覆盖四档页长多命中、P1–P4 分段越权与 HMATRIX 锁止。

---

# AVR32 MMU / HMATRIX 安全验证引擎

零第三方依赖的 C++17 隔离引擎（静态库 `avr32sec` + 单元测试 + 检视 CLI + 稳定 C ABI），供工业嵌入式实时内核安全验证宿主嵌入，还原 AT32AP7000（AVR32 AP）变长页 MMU 与 HMATRIX 总线矩阵的防护裁决。

寄存器位编码与 Linux AVR32 内核 `arch/avr32/include/asm/sysreg.h` 的位域定义一致：`MMUCR E@0 M@1 I@2 N@3 S@4`；`TLBEHI ASID[7:0] / I@8 / V@9 / VPN[31:10]`；`TLBELO W@0 / D@1 / SZ[3:2] / AP[6:4] / B@7 / G@8 / C@9 / PFN[31:10]`；`SZ=0/1/2/3` 对应 `1KiB/4KiB/64KiB/1MiB`。

## 目录结构

- `include/avr32/avr32_engine.hpp`：公共 C++ API、类型、故障码、流格式与 `Engine` 类。
- `include/avr32/c_api.h`：供 C/其他宿主使用的 `extern "C"` 稳定 ABI。
- `src/avr32_engine.cpp`：大端解析、寄存器解码、对齐校验、TLB 匹配/多命中、AP 裁决、分段、拆块/回绕、HMATRIX 策略。
- `src/c_api.cpp`：C ABI 封装（异常不跨边界）。
- `tests/test_avr32_engine.cpp`：零依赖自研测试框架与 30 个测试用例（570 项断言）。
- `tools/avr32_inspect.cpp`：字节流检视/演示/样本生成 CLI。
- `samples/avr32_sample.bin`：AV32 容器格式示例（187B，含攻击事件）。
- `samples/avr32_raw_image.bin`：520B 裸寄存器映像示例。
- `CMakeLists.txt`：构建静态库、测试与 CLI，并注册 CTest。

## 构建与测试

```bash
# 方式一：CMake + CTest（推荐）
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# 方式二：直接用 clang++/g++ 编译测试（无需 CMake）
clang++ -std=c++17 -O2 -Wall -Wextra -Iinclude \
  tests/test_avr32_engine.cpp src/avr32_engine.cpp src/c_api.cpp \
  -o avr32_tests && ./avr32_tests

# 内存/未定义行为插桩（macOS 上不要开 detect_leaks）
clang++ -std=c++17 -O1 -g -fsanitize=address,undefined \
  -Iinclude tests/test_avr32_engine.cpp src/avr32_engine.cpp src/c_api.cpp \
  -o asan_tests && ./asan_tests
```

CLI：

```bash
./build/avr32_inspect --demo                       # 内置端到端安全场景
./build/avr32_inspect samples/avr32_sample.bin    # 解析 AV32 容器流
./build/avr32_inspect --raw samples/avr32_raw_image.bin  # 解析 520B 裸映像
./build/avr32_inspect --write-sample /tmp/s.bin    # 生成容器样本
```

> 本环境的 CMake 脚本在 macOS 上会自动回退到 `/Library/Developer/CommandLineTools/usr/bin` 下的 `clang++/make/ar/ranlib`，规避 `/usr/bin` 下依赖 xcode-select 的 shim 失效问题；Linux 上使用系统工具链，无平台特殊依赖。

## 字节流输入格式

引擎支持两种大端输入，宿主也可直接调用 `Engine::applyRegister()` 与裁决 API，无需构造字节流。

**AV32 容器流（v1，可含验证事件）**：12B 头 `magic="AV32" | version=1(u16) | flags=0(u16) | record_count(u32)`，其后为定长记录：

- 寄存器记录（7B）：`kind=1 | reg_id(u16 BE) | value(u32 BE)`。
- 事件记录（21B）：`kind=2 | event_class(u8; 0内存/1 HM从机/2 HM配置) | privilege(u8) | access(u8) | reserved | master_id(u16) | address(u32) | size(u16) | asid(u8) | reserved | target_id(u16) | write_value(u32)`。

`reg_id` 编码：`MMUCR=0x0000`；`TLBEHI_i=0x0100+i`、`TLBELO_i=0x0200+i`（i=0..31）；`MCFG_m=0x0300+m`、`SCFG_s=0x0400+s`、`PRAS_s=0x0500+s`；`SFR_LOCK=0x0600`；`SFR_ROUTE_s=0x0700+s`。`StreamWriter` 可在宿主侧构造该流。

**裸寄存器映像（520B 固定布局）**：`MMUCR(u32) @0`；`32×(TLBEHI,TLBELO) @4`；`16×MCFG @260`；`16×SCFG @324`；`16×PRAS @388`；`SFR_LOCK @452`；`16×SFR_ROUTE @456`。

## 裁决语义

- **自然对齐强校验**：按 `SZ` 页长要求 VPN/PFN 字段中对应页内偏移的低位为 0（1KiB 无额外约束；4KiB 校验 bit[11:10]；64KiB 校验 bit[15:10]；1MiB 校验 bit[19:10]）。违例返回 `TlbAlignment`，条目被视为不可用并在加载报告中给出 Error 诊断，写表路径 `checkTlbWrite/installTlbEntry` 直接拒绝。
- **TLB 匹配**：`V=1` 且对齐有效；地址按页号位比较（`(va ^ vaBase) & ~(page-1) == 0`）；ASID 域满足 `entry.asid==当前ASID` 或 `G=1`（全局跨 ASID）或 `MMUCR.M=1`（共享模式合并 ASID 域）。
- **多命中冲突**：同一地址在同一 ASID 域下命中 ≥2 条有效条目（含同页长重复与 1MiB/64KiB/4KiB/1KiB 混合页长、含 G=1 跨 ASID）即返回 `TlbMultiHit` 并列出全部索引；写表路径通过区间相交 + ASID 域相交检测既有冲突，`analyzeTlbConflicts()` 输出全表冲突对，流加载时生成 Warning 诊断。
- **AP 权限矩阵**（`[AP][PrivMode]`，R/W/X）：

  | AP | Application | Supervisor |
  |---|---|---|
  | 000 | 无 | 无 |
  | 001 | 无 | R/W |
  | 010 | R | R/W |
  | 011 | R/W | R/W |
  | 100 | 无 | R/X |
  | 101 | R/X | R/X |
  | 110 | R | R |
  | 111 | R/W/X | R/W/X |

  拒绝返回 `PermissionDenied`；允许的写访问会建模置位 `D`（脏位）。`W/C/G/B/I` 等属性原样解码并参与匹配/报告。
- **分段映射**（引擎采用 AVR32 线性分段）：`P0..P7` 各 256MiB（`0x00000000` 起每段 +`0x10000000`），`U0=0x80000000`(512MiB)、`U1=0xA0000000`(512MiB)、`U2=0xC0000000`(1GiB)。`MMUCR.S=1` 时，默认保护掩码 `0x1E` 覆盖 **P1–P4**：Application 访问这些特权物理直映段一律 `SegmentPrivilege` 拒绝；Supervisor 按 `PA==VA` 恒等直映放行。掩码可经 `setProtectedSegmentMask()` 扩展到 P0/P5–P7 或关闭；`S=0` 时分段策略不生效，地址交由 TLB。
- **拆块与回绕**：`checkAccess(va,size,...)` 先检测 `va+size > 0x100000000` 的 32 位回绕（`AddressWrap`）；再按 1KiB 最小页帧把区间拆成逐块，每块独立走分段+TLB+权限裁决（天然覆盖跨 4KiB/64KiB/1MiB 页与跨 256MiB 段），任一一块失败即整体拒绝并保留 `chunks` 明细；同时标记 `crossedBoundary`（跨 4KiB）与 `unaligned`。
- **MMU 旁路**：`MMUCR.E=0` 时不查 TLB，恒等映射放行（分段策略仍按 S 生效）。

## HMATRIX 防护策略

- `MCFG` 解码 `ULBT[2:0]`；`SCFG` 解码 `SLOT_CYCLE[7:0]`、`DEFMSTR_TYPE[17:16]`、`FIXED_DEFMSTR[23:18]`（路由主控）以及引擎安全属性 `WRITE_PROTECT@24`（只读从机）、`PRIV_REQUIRED@25`（仅 Supervisor）；`PRAS` 解码 8 个主控的 4 位优先级；`SFR_LOCK` 为按从机号的粘滞锁掩码，`SFR_ROUTE_s` 保存路由/默认主控。
- 所有 MCFG/SCFG/PRAS/SFR_LOCK/SFR_ROUTE **配置写仅允许 Supervisor 主控**，Application 写入返回 `HmUnprivilegedConfig`。
- 对已置 SFR 锁位的从机，其 SCFG/PRAS/SFR_ROUTE 写（即使 Supervisor）返回 `HmRouteLocked`；SFR 锁位本身粘滞，清除已置位返回 `HmRouteLocked`。`commitConfigWrite()` 在校验通过后才提交，攻击尝试不会改变状态。
- 从机数据访问：`SCFG.PRIV_REQUIRED` 且主控为 Application → `HmSlavePrivilege`；`SCFG.WRITE_PROTECT` 时写 → `HmReadOnlyWrite`；从机号越界 → `HmUnknownTarget`。

## 宿主调用示例

```cpp
#include "avr32/avr32_engine.hpp"
using namespace avr32sec;

Engine engine;
engine.applyRegister(REG_MMUCR, MMUCR_E | MMUCR_S);
// ... 用 StreamWriter 或 applyRegister 装载 32 项 TLB 与 HMATRIX 配置 ...

AccessResult r = engine.checkAccess(0x10000000u, 4, AccessType::Write,
                                   PrivMode::Application, /*asid=*/0);
if (!r.allowed && r.fault == FaultCode::SegmentPrivilege) {
    // 命中 P1 分段越权，宿主记录安全事件
}

HmatrixResult hm = engine.checkConfigWrite(
    HmReg::Scfg, /*slave=*/3, /*master=*/4, PrivMode::Application, value);
// hm.fault == FaultCode::HmUnprivilegedConfig / HmRouteLocked / ...
```

C ABI 见 `include/avr32/c_api.h`（`avr32_engine_create/load_stream/translate/check_access/hm_check_*`），测试 `test_c_api_smoke` 演示用法。

## 测试覆盖矩阵

| 需求点 | 测试用例 |
|---|---|
| 大端流解析与位级解码 | `test_big_endian_codec`、`test_mmucr_decode`、`test_tlb_register_bit_decode`、`test_hmatrix_register_decode`、`test_stream_writer_roundtrip`、`test_raw_register_image`、`test_malformed_streams` |
| 四档页长对齐与翻译 | `test_four_page_sizes_translation`、`test_alignment_violation_rejected`、`test_stream_reports_alignment_error` |
| 四档页长多命中 | `test_multihit_for_each_page_size`（1KiB/4KiB/64KiB/1MiB 循环） |
| 混合页长 / G / ASID / M | `test_mixed_page_size_multihit`、`test_global_bit_cross_asid_multihit`、`test_asid_isolation_and_shared_mode` |
| 写表路径冲突 | `test_write_table_path_conflict_detection` |
| AP × 特权模式 × R/W/X | `test_ap_matrix_exhaustive`（独立规格矩阵 8×2×3 + 关键安全断言 + D 位） |
| P1–P4 分段越权 | `test_p1_to_p4_application_denied`、`test_p1_to_p4_supervisor_direct_allowed`、`test_segment_boundaries_and_switch`、`test_cross_segment_split_verification` |
| 跨页拆块 / 回绕 | `test_address_wrap_detection`、`test_cross_page_split_success_and_failure` |
| HMATRIX 锁止与越权 | `test_hm_unprivileged_config_blocked`、`test_hm_locked_route_tamper_blocked`、`test_hm_lock_commit_lifecycle`、`test_hm_readonly_and_privileged_slaves`、`test_hm_bus_transaction_dispatch`、`test_hm_stream_attack_replay` |
| 端到端 / C ABI | `test_end_to_end_security_image`、`test_c_api_smoke` |

当前结果：`avr32_tests` 570 项检查全部通过；CTest 2/2 通过；`-Werror -Wall -Wextra -Wpedantic` 严格编译干净；AddressSanitizer + UndefinedBehaviorSanitizer 下无报告。
