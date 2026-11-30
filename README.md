机密计算云宿主机 Intel SGX 安全治理平台与飞地页隔离审核模块在审计 SGX2 动态飞地内存管理（EDMM）操作序列或校验 Enclave Page Cache Map（EPCM）元数据快照时，需要对 `SECS` 飞地线性地址围栏、EPCM 权限位不变量及 `EAUG` / `EMODPR` / `EMODT` / `EBLOCK` / `ETRACK` / `EACCEPT` 跨页降权状态机执行静态安全核验，防止不可信宿主机操作系统绕过 `EACCEPT` 确认强行篡改飞地页权限、借 `EMODPR` 实施反向提权或跳过 `EBLOCK`/`ETRACK` 导致旧核心 TLB 残留高权限缓存、在 EPCM 中构造违反 W^X 或只写不可读（`W && !R`）非法权限组合，或使 `TCS` 入口点指向可写/未确认页面破坏飞地执行完整性。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **`SECS` 飞地地址围栏与 EPCM 页表项硬件不变量核验**：解析每个飞地的 `SECS`（`BASEADDR`、`SIZE` 必须为 2 的幂次且 `>= 4096`、`BASEADDR` 按 `SIZE` 自然对齐、`INIT` 初始化标志）及全部 EPCM 页条目（`VALID`、`R`、`W`、`X`、`PT` 类型枚举 `PT_SECS=0`/`PT_TCS=1`/`PT_REG=2`/`PT_VA=3`/`PT_TRIM=4`/`PT_SS_FIRST=5`/`PT_SS_REST=6`、`ENCLAVESECS`、`ADDRESS` 4 KiB 对齐线性地址、`PENDING`、`MODIFIED`、`PR`、`BLOCKED`）；逐页核验硬件与隔离不变量：(a) 严厉拦截 `W == 1 && R == 0`（Intel SGX 硬件禁止只写无读权限 `EPCM_WRITE_WITHOUT_READ`）；(b) 在严格 W^X 策略下阻断任何 `PT_REG` 页同时置位 `W == 1 && X == 1`（`EPCM_WX_VIOLATION`）；(c) 强制 `PT_SECS` 与 `PT_TCS` 页的 `R`/`W`/`X` 位全零；(d) 校验所有归属同一 `ENCLAVESECS` 的有效页（`PT_REG`/`PT_TCS`/`PT_TRIM`）其 `ADDRESS` 完整落于 `[SECS.BASEADDR, SECS.BASEADDR + SECS.SIZE)` 围栏内且同一飞地内严禁两个 `VALID` 物理页映射到相同线性地址（拦截 `EPCM_DUPLICATE_ADDRESS` 与跨飞地 `ENCLAVESECS` 非法引用）。
2. **SGX2 EDMM (`EAUG` / `EMODPR` / `EMODT` / `EBLOCK` / `ETRACK` / `EACCEPT`) 跨页降权与 TLB 屏障核验**：按序重放调用方传入的 EDMM 指令事件序列并维护精确的每页 EPCM 状态机与每飞地 `ETRACK` 跟踪周期：(a) `EMODPR` 仅允许作用于 `VALID && !BLOCKED && !PENDING && !MODIFIED && PT == PT_REG` 页面，且新权限必须是原权限的严格子集或等集（严厉拦截利用 `EMODPR` 反向增加 `W` 或 `X` 权限的 `EMODPR_PRIVILEGE_ESCALATION`），执行后置位 `PR = 1` 并标记该页需要 TLB 刷新屏障；(b) `EMODPR` 生效前必须依次经过 `EBLOCK`（或页级阻塞标记）与 `ETRACK` 屏障以及飞地内的 `EACCEPT(expected_secinfo)`（要求 `secinfo` 目标权限与页类型精确匹配）方可清除 `PR` 并收敛为新权限，严厉拦截跳过 `ETRACK` 导致旧核心 TLB 残留高权限（`MISSING_ETRACK_TLB_BARRIER`）或缺失 `EACCEPT` 的单方面降权声明（`UNACCEPTED_PERMISSION_CHANGE`）；(c) `EAUG` 仅允许向已初始化飞地空闲线性地址添加 `PT_REG` 页并强制初始状态 `PENDING = 1`、权限仅允许 `R|W`（无 `X`），未经 `EACCEPT` 清除 `PENDING` 前禁止作为可执行页或执行 `EMODPR`；(d) `EMODT` 将 `PT_REG` 转为 `PT_TRIM` 时置位 `MODIFIED = 1`，未完成 `EACCEPT` 与 `EBLOCK`/`ETRACK` 屏障前严厉禁止 `EREMOVE` 回收该 EPC 页（`PREMATURE_EREMOVE_VIOLATION`）。
3. **跨页 `TCS` 线程入口隔离与最终飞地权限闭包审计**：解析全部 `PT_TCS` 页配置（`OENTRY` 入口偏移、`OSSA` 状态保存区偏移、`NSSA >= 1`、`CSSA` 及 `OFSBASE`/`OGSBASE`），校验所有 `SECS.BASEADDR + offset` 无 64 位回绕且覆盖页严格落于飞地围栏内；在最终 EPCM 快照中强制每个 `TCS` 的 `OENTRY` 目标页满足 `VALID && PT == PT_REG && X == 1 && W == 0 && !PENDING && !MODIFIED && !BLOCKED && !PR`（精准阻断入口指向可写页、数据页或未确认页 `TCS_INVALID_ENTRY_PAGE`）；强制 `OSSA` 对应的全部 SSA 帧页满足 `PT_REG && R == 1 && W == 1 && X == 0 && !PENDING`；且在最终稳态核验下严厉拦截残留任何未确认 `PR == 1` 或 `MODIFIED == 1` 的悬空状态页。

## 实现概览

本仓库提供一个零第三方依赖的 C++17 静态库 `sgx_epcm_audit`：

- `include/sgx_audit/epcm_audit.h`：公开数据模型、错误码、`validate_snapshot` 静态审计接口以及 `audit_edmm` 事件重放接口。
- `src/epcm_audit.cpp`：SECS/EPCM 不变式检查、TCS 入口/SSA 闭包审计和 EDMM 每页状态机。
- `tests/audit_tests.cpp`：合法飞地、合法 EAUG/EMODPR 序列及全部指定攻击场景的单元测试。

审计器不会信任宿主机传入的 `PR`、`BLOCKED`、`PENDING`、`MODIFIED` 等标志。EDMM 重放为每个飞地维护独立 ETRACK epoch：`EBLOCK` 记录阻塞 epoch，只有随后发生的 `ETRACK` 才会把该页标记为 TLB 已跟踪，`EACCEPT` 必须同时满足阻塞、ETRACK 与精确 `SECINFO` 才能清除 `PR`/`MODIFIED`。最终快照还会执行 TCS `OENTRY`/SSA 页权限闭包和悬空状态检查。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译（MSVC 下使用 `/W4 /WX`）。可用 `-DSGX_AUDIT_BUILD_TESTS=OFF` 仅构建静态库。

## API 使用

```cpp
#include "sgx_audit/epcm_audit.h"

sgx_audit::Snapshot initial = /* SECS + EPCM pages + TCS configs */;
std::vector<sgx_audit::EdmmEvent> events = /* EAUG/EACCEPT/EMODPR/... */;

sgx_audit::Snapshot final_state;
sgx_audit::AuditReport report =
    sgx_audit::audit_edmm(initial, events, final_state);
if (!report.ok()) {
    for (const auto& diagnostic : report.diagnostics()) {
        // diagnostic.code, diagnostic.detail, diagnostic.event_index
    }
}
```

关键诊断标签包括 `EPCM_WRITE_WITHOUT_READ`、`EPCM_WX_VIOLATION`、`EPCM_DUPLICATE_ADDRESS`、`EMODPR_PRIVILEGE_ESCALATION`、`MISSING_ETRACK_TLB_BARRIER`、`UNACCEPTED_PERMISSION_CHANGE`、`PREMATURE_EREMOVE_VIOLATION` 与 `TCS_INVALID_ENTRY_PAGE`。`AuditPolicy::strict_wx` 控制严格 W^X 策略，`require_steady_state` 控制最终 `PR`/`MODIFIED` 悬空状态检查，`ssa_frame_size` 默认每个 SSA 帧 4 KiB。

交付头文件、源码、构建配置与单元测试，覆盖合法 SGX2 飞地（含合规 `SECS`、W^X `PT_REG` 代码/数据页、`TCS` 入口、完整 `EAUG`->`EACCEPT` 及 `EMODPR`->`EBLOCK`->`ETRACK`->`EACCEPT` 跨页降权序列）全量通过、EPCM 构造 `W && !R` 或 `W && X` 违例、同一飞地双物理页映射相同线性地址、`EMODPR` 试图反向提权、`EMODPR` 跳过 `ETRACK` 屏障或缺失 `EACCEPT`、`EMODT` 未经 `EACCEPT` 即执行 `EREMOVE`，以及 `TCS.OENTRY` 指向可写或未确认 `PENDING` 页面等系统安全场景。
