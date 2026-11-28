# hvgate

轻量级 Type-1 Hypervisor 的 **VMLAUNCH 上线前安全门禁** 静态库。在每个 vCPU
进入客户机之前，对 VMCS 控制快照、4 级 EPT 页表与 MSR/I/O 拦截位图做一致性与
隔离核验，避免客户机直接读写宿主敏感 MSR、绕过特权端口拦截，或借 EPT 大页 /
内存类型映射破坏 Hypervisor 内存隔离。

纯 C++17、无外部依赖，使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror`
零告警编译。

## 目录结构

```
include/hvgate/hvgate.h   公共数据结构、策略与审计 API（唯一对外头文件）
src/internal.h            内部位运算 / 区间 / 保留位工具
src/common.cpp            违规码、严格默认策略、跨 VM 可写帧注册表
src/vmcs.cpp              VMCS 控制字段 + CR 固定位 + EPTP 核验
src/ept.cpp               4 级 EPT 遍历、误配/保留位/隔离/区间合并
src/bitmaps.cpp           4KB MSR 位图与 8KB I/O 位图审计
src/gate.cpp              run_prelaunch_gate 整合入口
tests/test_hvgate.cpp     自包含单元测试（无第三方框架）
```

## 构建与测试

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

产物为静态库 `libhvgate.a` 与测试可执行文件 `hvgate_tests`。

## 核验能力

**VMCS（`audit_vmcs`）**
- 按 `IA32_VMX_TRUE_*_CTLS` 的必 0 / 必 1 掩码校验 Pin、Primary/Secondary
  Processor-Based、VM-Exit、VM-Entry 五类控制字段。
- 强制开启 EPT、MSR Bitmaps、I/O Bitmaps、Secondary Controls、`INVD` 退出、
  `WBINVD` 退出与 `Host Address-Space Size`；默认禁止 Unrestricted Guest
  （可经 `GatePolicy` 调整）。`VMXON` 在 VMX non-root 下架构上必然 VM-Exit。
- 按 `IA32_VMX_CR0/4_FIXED0/1` 校验 Guest/Host 的 Mask 与 Read Shadow。
- 校验 EPTP：内存类型必须 WB、页表步长必须 4 级、保留位为零、物理基址不越
  `MAXPHYADDR` 且 4KB 对齐；校验 VPID 范围与位图指针对齐。

**EPT（`audit_ept`）**
- 经物理内存回调遍历 PML4E→PDPTE→PDE→PTE，支持 4KB / 2MB / 1GB 页。
- 拦截 `W=1 && R=0` 的 EPT Misconfiguration、非法内存类型 `2/3/7`、各级
  保留位非零、物理地址超出 `MAXPHYADDR`、大页基址未对齐。
- 输出按 GPA 合并后的有效 R/W/X 映射区间；拦截指向 Hypervisor 内存、VMCS
  区域、MSR/I/O 位图自身页或未授权 MMIO 的映射，并区分大页跨边界部分覆盖。
- `SharedPageRegistry` 检测不同 VM 对同一宿主物理帧的可写别名；只读共享放行。

**位图（`audit_msr_bitmap` / `audit_io_bitmap`）**
- MSR 位图按 SDM 四个 1KB 区域（低/高地址 × 读/写）定位拦截位，核验
  `IA32_LSTAR`、`IA32_SYSENTER_EIP`、`IA32_PAT`、`IA32_EFER` 等敏感 MSR 的
  写（及策略要求的读）拦截位。
- I/O 位图 A/B 覆盖 `0x0000–0xFFFF`，逐端口核验受限区间（PCI 配置口
  `0xCF8–0xCFF`、CMOS `0x70–0x71`），多字节 / 跨 4KB 边界访问因逐位检查而
  无法透传。

`GatePolicy::strict_default()` 预置上述敏感 MSR 与受限端口；所有审计均返回
`Report`，`report.ok()` 为真才允许执行 `VMLAUNCH`。

## 测试覆盖

合法全量配置、EPT `W=1,R=0` 误配、2MB 大页跨边界覆盖 VMCS 页、4KB 直映保护
页、跨 VM 可写别名（只读共享放行）、`IA32_LSTAR` 写拦截漏置、PCI `0xCF8`
透传、TRUE_CTLS 掩码违例、EPTP 内存类型/步长/高位违例、非法内存类型与保留
位、未授权 MMIO、Unrestricted Guest、CR0 FIXED 违例等。
