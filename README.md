# tdisp_guard — TDISP TDI 生命周期与 MMIO 映射校验库

面向机密计算安全监视器（Security Monitor / TSM）的可嵌入 C++17 静态库，
在 PCIe 设备直通绑定（passthrough binding）之前，对 TDISP
（TEE Device Interface Security Protocol）接口报告实施拦截式校验，
确立可信设备边界。

## 防护目标

- **配置空间锁定后不可变**：`LOCK_INTERFACE` 时固化配置空间 SHA-256 指纹与
  MMIO 映射基线；锁定后的任何报告必须与基线严格一致，否则隔离接口。
- **阻断非法状态跳转**：仅允许 TDISP 状态机的合法边
  （`Insecure -> Locked -> Running`，以及回退与 `Error` 恢复路径）。
- **阻断越界 MMIO 声明**：每个区间必须非空、无地址回绕、尺寸为 2 的幂、
  自然对齐、落在平台授权地址窗口内，且报告内部不得自重叠。
- **阻断跨租户接口归属冲突**：已绑定 TDI 的 MMIO 映射受占用保护，其他 TDI
  （其他租户）声明重叠 GPA 时被拒绝并进入 `Error` 态；锁定后的状态操作仅
  允许所属租户发起。

## 状态机

```
        lock                 REQUEST_INTERFACE_STATE
Insecure ───────► Locked ───────────────────────► Running
    ▲              │  ▲                              │
    │   unlock     │  └────────── stop ──────────────┘
    └──────────────┘
    │              │
    └──► Error ◄───┘  (任意安全违规 / forceError；仅允许 Error -> Insecure 恢复)
```

禁止的边包括 `Insecure -> Running`（必须先锁定）、`Running -> Insecure`
（必须先回 Locked 再解锁）以及 `Error` 态下除恢复外的一切请求。

## 目录结构

| 路径 | 说明 |
| --- | --- |
| `include/tdisp/tdisp_types.hpp` | 状态/错误码、TDI 标识、租户、MMIO、报告与上下文类型 |
| `include/tdisp/sha256.hpp` | 无依赖 SHA-256，配置空间指纹计算 |
| `include/tdisp/tdisp_validator.hpp` | 无状态策略引擎（状态机表 + MMIO 形状/基线规则） |
| `include/tdisp/tdisp_monitor.hpp` | 监视器门面：TDI 注册表、互斥、租户归属、直通门禁 |
| `src/` | 上述模块实现 |
| `tests/` | SHA-256 KAT、校验器、监视器集成、并发冒烟测试 |
| `demo/monitor_demo.cpp` | 合法绑定与三类违规拦截的端到端演示 |

## 集成方式

```cpp
#include "tdisp/tdisp_monitor.hpp"

tdisp::TdispMonitor monitor(
    {{0x80000000ULL, 0x40000000ULL}});          // 平台授权 GPA 窗口

monitor.registerInterface(tdiId);
auto r1 = monitor.interceptReport(report);      // 每份报告先拦截
auto r2 = monitor.lockInterface(lockRequest);   // 锁定并冻结基线
auto r3 = monitor.requestStateChange(runReq);   // Locked -> Running
auto r4 = monitor.authorizePassthrough(tdiId, tenant);  // 绑定前最终门禁
```

所有 API 以 `ValidationResult { TdispStatus, detail }` 返回，不使用异常；
库源码在 `-fno-rtti -fno-exceptions -Wall -Wextra -Wpedantic -Wshadow
-Wconversion -Werror` 下编译通过，适合嵌入监视器固件/EL0 组件。
`TdispMonitor` 内部以 `std::mutex` 串行化，可被多核监视器并发调用。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/monitor_demo
```

若环境中 `/usr/bin/ar` 为不可用的 Xcode shim，可在首次配置时显式指定：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

可用 CMake 开关：`TDISP_BUILD_TESTS`、`TDISP_BUILD_DEMO`（默认均为 ON）。

## 拦截语义

- 报告/锁定/状态请求中的策略违规会将该 TDI 置入 `Error` 并累加
  `errorCount`，后续直通门禁一律拒绝；调用 `recover()` 清理绑定后才能
  重新走完整生命周期。
- 报告序号必须严格递增，重放或回退序号以 `StaleReportSequence` 拒绝。
- 解锁（回到 `Insecure`）会清除租户归属与全部冻结基线；已绑定的 TDI
  禁止直接注销。
