# SGX2 EPCM / SECS / TCS 隔离核验库

面向机密计算宿主机管理面、VMM 与运行时控制面的 C++17 header-only 核验库。库不依赖第三方组件，可在调度 `ECREATE`、`EADD`、`EAUG`、`EMODPR`、`EMODT`、`ETRACK`、`EREMOVE`、`EWB` 前执行架构级静态检查和 SGX2 序列闸门审计。

## 文件

- `include/sgx_verifier/sgx_verifier.hpp`：全部类型、报告、静态核验器和 SGX2 状态机。
- `tests/test_sgx_verifier.cpp`：零外部依赖单元测试，覆盖合规生命周期与所有要求的攻击样例。
- `CMakeLists.txt`：`sgx_verifier` INTERFACE 库与 `sgx_verifier_tests` 测试目标。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试目标使用以下选项编译并将告警视为错误：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Wpedantic \
  -Iinclude tests/test_sgx_verifier.cpp -o sgx_verifier_tests
```

## 嵌入方式

```cpp
#include "sgx_verifier/sgx_verifier.hpp"

using namespace sgx_verify;

Policy policy;
policy.elrange = ElRange{0, 1ULL << 40};

SgxVerifier verifier(policy);
Report report = verifier.verify_snapshot(snapshot);
if (!report.ok()) {
    return;
}
```

`SgxSnapshot` 包含多个 `EnclaveInstance`（`Secs` 与 `TcsDescriptor`）和 `EpcmRecord` 表。每条 EPCM 记录保留物理页地址、`VALID`、`R/W/X`、页类型、`ENCLAVESECS`、`ENCLAVEADDRESS`、`PENDING`、`MODIFIED`、`BLOCKED` 与 PR 状态。

动态序列可使用 `Sgx2Auditor`：

```cpp
Sgx2Auditor auditor(policy);
auditor.load_snapshot(snapshot);

auditor.modpr(page_physical, kPermRead);
auditor.modt_trim(page_physical);
auditor.eblock(page_physical);
auditor.etrack(page_physical, {thread_1, thread_2});
auditor.thread_exit(epoch, thread_1);
auditor.thread_exit(epoch, thread_2);
auditor.accept_trim(page_physical);
Report removal = auditor.eremove(page_physical);
```

## 核验能力

- SECS：`SIZE` 非零且为 2 的幂；`BASEADDR` 按 `SIZE` 自然对齐；范围不溢出且位于策略 ELRANGE；SECS 保留字段为零；`DEBUG`/`MODE64BIT` 按 `Deny`、`Allow` 或 `Require` 策略检查。
- 布局：`SSAFRAMESIZE`、`OSSA`、`NSSA`、`OENTRY`、`OFSBASE`、`OGSBASE` 做范围、页对齐、乘法溢出和区间包含检查；TCS 页、SSA 数组、FS/GS 锚点两两检测重叠；TCS/SSA 不得覆盖 `X=1` 的 `PT_REG` 代码页；`OENTRY` 必须落在可执行 `PT_REG` 页。
- EPCM：检查物理地址和 `ENCLAVEADDRESS` 对齐、保留权限位、页类型与类型权限；`PT_TCS`/`PT_SECS`/`PT_VA` 不得带 `R/W/X`；`PT_REG` 禁止 `W=1 && X=1`；重复物理页若属于不同 `ENCLAVESECS` 则判定跨 Enclave 别名。
- 快照一致性：校验 SECS EPCM 记录、TCS 对应 `PT_TCS` 记录、owner 注册、Enclave 地址范围和同一 Enclave 内虚拟地址别名。
- SGX2 序列：`EAUG` 页面保持 `PENDING`，只有 `EACCEPT` 后才能设置最终权限；禁止绕过 `EACCEPT` 将 PENDING 页转为可执行；`EMODPR` 只能删除权限位；裁剪路径强制 `EMODT`/`EBLOCK` 先于 `ETRACK`，并要求 ETRACK 时刻所有活跃线程退出旧 Epoch；未满足闸门时 `EREMOVE`/`EWB` 被拒绝，页面保留有效状态；`EREMOVE` 成功后物理页才可分配给新 Enclave。

## 测试覆盖

内置测试包含 86 项检查，覆盖合规 SGX2 快照与生命周期、`BASEADDR` 非 `SIZE` 对齐、ELRANGE/保留字段/属性策略、SSA 与代码页重叠、TCS 权限和越界、`PT_REG` W+X、跨 Enclave 物理页别名、PENDING 绕过 EACCEPT、EMODPR 权限回退、未 ETRACK 提前 `EREMOVE`/`EWB`、旧 Epoch 线程未退出、乱序 EBLOCK/ETRACK、裁剪接受后移除及移除后安全重用。
