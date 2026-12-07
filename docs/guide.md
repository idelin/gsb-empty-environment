# VTL 内存隔离仿真库（vtl_isolation）

面向机密计算 / 内核完整性仿真平台的纯 C++17 标准库：在单个仿真核心中
维护 VBS（Virtualization-Based Security）下 VTL0 普通内核与 VTL1 安全内核
之间的 GPA 二级地址转换权限、VTL1 保护掩码、HVCI（Hypervisor-Protected
Code Integrity）严格 W^X 生命周期，以及 `VTL_CALL` / `VTL_RETURN` 跨域
屏障。无任何第三方依赖，可直接嵌入仿真平台。

## 目录结构

```
include/vtl/
  types.hpp         常量、VTL/调用方/页粒度/访问类型/保护掩码/HVCI 状态枚举
  error.hpp         ErrorCode、Status、Result<T>
  permissions.hpp   PagePerms（读/写/用户执行/内核执行）与掩码 AND 压制
  context.hpp       CpuContext、受保护寄存器、VTL_CALL 请求/结果、安全事件
  sha256.hpp        纯标准库 SHA-256 与签名可信策略 SignatureAuthority
  memory_core.hpp   VtlMemoryCore 公共接口
  vtl.hpp           伞头文件
src/
  sha256.cpp        SHA-256 与签名校验实现
  memory_core.cpp   权限/掩码/HVCI/大页/VTL 调用全部策略实现
tests/
  test_framework.hpp  零依赖单元测试框架（注册宏 + CHECK + 汇总退出码）
  test_helpers.hpp    测试辅助
  test_permissions.cpp    VTL 权限压制与跨域修改边界（6 例）
  test_hvci.cpp           HVCI W^X 生命周期与签名校验（5 例）
  test_large_page.cpp     2 MiB 拆分一致性与别名攻击（4 例）
  test_vtl_call.cpp       非法 VTL_CALL 拦截与上下文隔离（4 例）
  main.cpp
examples/demo.cpp   端到端场景演示（同时注册为 ctest 冒烟用例）
```

## 构建与测试

```sh
cmake -S . -B build -G "Unix Makefiles"
cmake --build build -j
ctest --test-dir build --output-on-failure

# 直接运行
./build/vtl_tests     # 19 个单元测试
./build/vtl_demo      # 33 项端到端检查
```

也可用任意支持 C++17 的编译器直接编译，例如：

```sh
clang++ -std=c++17 -Wall -Wextra -Iinclude \
  tests/main.cpp tests/test_*.cpp src/sha256.cpp src/memory_core.cpp \
  -o vtl_tests
```

本仓库在 Apple clang 21（C++17）下验证：默认警告集零警告；
`-Werror -Wshadow -Wconversion` 严格构建通过；AddressSanitizer +
UndefinedBehaviorSanitizer 下 19/19 测试通过。

## 安全模型与不变量

### 1. 页与粒度

- 规范状态以 **4 KiB 帧**为键：`FrameState` 持有 VTL0 权限、VTL1 权限、
  VTL1 保护掩码、HVCI 生命周期状态与 TLB 刷新标记。
- **2 MiB 大页**由 512 个连续 4 KiB 帧组成 `LargeRegion`。未拆分时，
  2 MiB 粗粒度操作原子作用于全部 512 帧；`splitLargePage` 后：
  - 全部子帧继承拆分前的权限/掩码/HVCI 状态；
  - 2 MiB 粗句柄变为失效别名，再做粗粒度修改返回 `CoarseAliasSplit`；
  - 未拆分区域上的 4 KiB 修改返回 `FineGrainedOnCoarsePage`（必须先拆分）。

该单一粒度互斥规则保证不存在“粗别名与细别名状态分叉”，VTL0 无法借
大页拆分别名绕过 VTL1 屏障。

### 2. 权限压制（类似 HvModifyVtlProtectionMask）

每个 GPA 的有效 VTL0 访问权限 = `VTL0 SLAT 权限` 按位 AND
`VTL1 保护掩码展开位`：

| 掩码 | 读 | 写 | 用户态执行 | 内核态执行 |
| --- | --- | --- | --- | --- |
| `NoAccess` | 0 | 0 | 0 | 0 |
| `ReadOnly` | 1 | 0 | 0 | 0 |
| `ReadWrite` | 1 | 1 | 1 | 1（执行仍受 SLAT/HVCI 约束） |
| `NoExecute` | 1 | 1 | 0 | 0 |

边界规则：

- `modifyVtlProtectionMask` 仅接受 `Caller::Vtl1`；VTL0 调用返回
  `InsufficientPrivilege` 并记录 `SecurityViolation`。
- 掩码严于默认 `ReadWrite` 的页视为“VTL1 已保护页”；VTL0 对其
  `modifyPermissions` 一律返回 `ProtectedByVtl1`（即使是自我收紧）。
- VTL0 修改 VTL1 权限返回 `CrossVtlModification`；若请求中带任何执行位，
  返回更具体的 `Vtl1ExecInjectionDenied`（禁止向 VTL1 注入可执行映射）。
- VTL1 自身的访问判定只看 `FrameState.vtl1`，不受其施加给 VTL0 的掩码影响。

### 3. HVCI 严格 W^X 生命周期

HVCI 开启（`CoreConfig.hvciEnabled`，默认 true）时：

- 任何权限修改的结果都不得同时满足 `vtl0.write && vtl0.kernelExecute`，
  否则 `HvciWxViolation`（对 VTL0/VTL1/hypervisor 调用方同等强制）。
- 页面生命周期状态机：

```
Writable --authorizeKernelExec(合法签名+可信摘要)--> ExecAuthorized
             ^                                          |
             |                                          | revokeKernelExec
             |                                          v
             +-- restoreWritable <-- flushTlb/All -- Revoked(flushPending)
```

- `authorizeKernelExec` 先用内置 SHA-256 校验代码摘要与签名一致
  （不一致 `SignatureInvalid`），再确认摘要位于 `SignatureAuthority`
  可信 CI 策略（否则 `SignatureNotTrusted`）；通过后原子置
  `kernelExecute=true`、`write=false`。
- `ExecAuthorized` 状态下通用改权或 `restoreWritable` 直接回退返回
  `HvciExecLocked`，必须先 `revokeKernelExec`。
- 撤销后进入 `Revoked` 且 `flushPending=true`；此时恢复可写返回
  `TlbFlushRequired`，必须先 `flushTlb(gpa)` 或 `flushTlbAll()`。
- 刷新后仍只能经 `restoreWritable` 回到 `Writable`（通用改权路径保持
  生命周期锁）。
- `auditHvciInvariants()` 扫描全部帧，报告 W^X 组合与生命周期状态不一致。

### 4. VTL_CALL / VTL_RETURN 屏障

- VTL1 入口点通过 `registerVtl1Entry` 登记白名单（仅 VTL1/hypervisor；
  GPA 必须满足 `CoreConfig.entryAlignment`，默认 4 KiB 对齐；帧必须已映射）。
- `callVtl1` 依次校验：活动会话（禁止嵌套）→ 目标对齐
  （`EntryMisaligned`）→ 白名单精确匹配（`EntryNotWhitelisted`）→
  帧存在 → 目标帧具备 VTL1 内核执行位（`EntryNotExecutable`）。
  地址按规范 4 KiB 帧解析，2 MiB 拆分前后同一 GPA 的入口身份连续，
  相邻 4 KiB 别名或未对齐偏移无法通过。
- 上下文隔离：进入 VTL1 的 `CpuContext` 以 hypervisor 持有的规范
  `vtl1Context_`（CR3/CR4/MSR_STAR/SECURE_KEY）为基础，仅传递调用 ABI
  的 GPR 参数与目标 RIP；请求中夹带的 `protectedRegs` 永不复制，
  被剥离并记录 `ProtectedRegisterInjectionBlocked`。VTL0 经
  `readProtectedRegister`/`setProtectedRegister` 访问 VTL1 受保护寄存器
  返回 `ProtectedRegisterDenied`。
- `vtlReturn` 仅接受 `Caller::Vtl1` 且会话 ID 匹配；返回保存的 VTL0
  上下文（其受保护寄存器取自规范 VTL0 上下文），随后清除活动会话；
  无会话/错 ID 分别返回 `NoActiveVtlCall`/`InvalidVtlReturn`。

所有策略拒绝与状态迁移都会写入 `SecurityEvent` 审计流
（`core.events()` / `core.eventsOf(EventKind::...)`），便于平台对接
告警与取证。

## 最小用法

```cpp
#include "vtl/vtl.hpp"
using namespace vtl;

VtlMemoryCore core;                       // HVCI 默认开启，入口对齐 4 KiB
core.map4K(0x1000, PagePerms{true, true, false, false},
           PagePerms{true, true, false, true});

// VTL1 收紧 VTL0 可见性
core.modifyVtlProtectionMask(Caller::Vtl1, 0x1000,
                             PageSize::Size4K, ProtectionMask::ReadOnly);
core.checkAccess(0x1000, Vtl::Vtl0, Access::Write); // Result<bool> -> false

// VTL0 的越权尝试被拒
core.modifyVtlProtectionMask(Caller::Vtl0, 0x1000,
                             PageSize::Size4K, ProtectionMask::NoAccess);
// -> Status.code() == ErrorCode::InsufficientPrivilege
```

## 测试与需求对应

| 任务要求 | 测试套件 / 用例 |
| --- | --- |
| VTL 权限压制 | `PermissionSuppression` 6 例：掩码真值表、SLAT AND、VTL0 禁改掩码、保护页禁改属性、VTL1 执行注入拦截、掩码解除后恢复管理 |
| HVCI 严格 W^X 生命周期 | `HvciLifecycle` 5 例：SHA-256 向量、W+KX 全路径拒绝、签名→授权→撤销→刷 TLB→恢复全链路、全局刷新与重入、关闭模式与审计器 |
| 大页拆分一致性 | `LargePageSplit` 4 例：拓扑对齐、512 帧传播与继承、粒度互斥/陈旧别名、拆分别名攻击端到端拦截 |
| 非法 VTL_CALL 拦截 | `VtlCall` 4 例：合法调用与上下文隔离、未对齐/非白名单/不可执行拦截、受保护寄存器注入剥离、大页别名入口绕过失败与嵌套拦截 |
