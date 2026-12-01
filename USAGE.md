# TDX PAMT/SEPT 生命周期核验库

`tdx_audit` 是一个无第三方依赖的纯 C++17 静态核验库，用于在 VMM 控制面调用
Intel TDX Module 内存生命周期接口之前，审计 PAMT 所有权、SEPT 状态与 Shared Bit、
以及 `AUG / BLOCK / TRACK / PROMOTE / DEMOTE / REMOVE` 序列和 Epoch 排空条件。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以使用题目要求的严格警告直接编译内置测试：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  tests/test_tdx_audit.cpp src/tdx_memory_audit.cpp \
  -o tdx_audit_tests
./tdx_audit_tests
```

## 主要文件

- `include/tdx_audit/tdx_memory_audit.hpp`：公共类型、错误码、`PamtTree`、`SeptTree`
  和 `TdxMemoryAuditor` 接口。
- `src/tdx_memory_audit.cpp`：表项校验、状态迁移、事务式生命周期审计和 Epoch 屏障。
- `tests/test_tdx_audit.cpp`：无第三方测试框架的单元测试，共 10 个测试用例。
- `CMakeLists.txt`：构建 `tdx_audit` 静态库和 `tdx_audit_tests`，并注册 CTest。

## 审计模型

PAMT 使用 `4K / 2M / 1G` 三级粒度键维护 `PT_NDA`、`PT_REG`、`PT_TDR`、
`PT_TDCX`、`PT_TDVPR`、`PT_EPT` 表项及 `OWNER TDR`。增量校验会拒绝：

- 未对齐或地址溢出的表项；
- 控制页/普通页引用不存在的 `PT_TDR`；
- 不同 TD 对同一物理范围的别名；
- 同一 TD 内 1G/2M 大页与 4K/2M 子页重叠；
- 已由 `PT_REG` 占用的页被再次登记为另一个 TD 的控制页或普通页。

SEPT 支持 4 级和 5 级根表，状态包括 `SEPT_FREE`、`SEPT_MAPPED`、
`SEPT_PENDING`、`SEPT_BLOCKED` 和 `SEPT_PENDING_BLOCKED`。审计会检查：

- GPA Shared Bit（bit 47）与 `PagePrivacy` 一致；
- 私有 GPA 只能映射到同一 TD 拥有的私有 `PT_REG`；
- 共享 GPA 只能映射到 `PT_NDA` 或显式共享的 `PT_REG`；
- 同一 TD 内私有/共享 GPA 别名和私有/共享 HPA 别名；
- 不同粒度 GPA 区间重叠与非法状态迁移。

## 生命周期顺序

典型受审计序列为：

```text
registerTd(tdr_pa)
registerVcpu(tdr_pa, vcpu_id)
augmentPage(...)              # 默认建立 SEPT_PENDING；accepted=true 可直接建立 MAPPED
acceptPage(...)               # PENDING -> MAPPED（TDG.MEM.PAGE.ACCEPT 对应辅助迁移）
blockPage(epoch)              # MAPPED -> BLOCKED；PENDING -> PENDING_BLOCKED
trackMemory(epoch)            # 对应 TDH.MEM.TRACK
recordVcpuExit(...)          # 每个活跃 vCPU 对同一旧 Epoch 退出
removePage(...)               # 或 promotePages(...)
```

`REMOVE` 和 `PROMOTE` 必须存在对应 `BLOCK` 票据、同 Epoch 的 `TRACK` 完成记录，
并且所有已注册活跃 vCPU 都记录该 Epoch 退出。任一条件不满足时返回带
`AuditCode` 的 `AuditResult`，失败操作不会提交其删除/合并结果。

`promotePages` 要求一个 2MB 对齐范围内恰好 512 个连续 4KB 子页：

- GPA/HPA 均按 `base + index * 4K` 连续；
- 所有子页在 `BLOCK` 前均为 `SEPT_MAPPED`，因此混入 `SEPT_PENDING` 会被
  `PromoteChildState` 拒绝；
- 所有子页当前为从 `MAPPED` 迁移得到的 `SEPT_BLOCKED`；
- 每个 HPA 都有同一 TD 的私有 `PT_REG`；
- Epoch 屏障完成后，原子替换为一个 2MB `PT_REG` 和一个 2MB `SEPT_MAPPED`。

`demotePage` 执行反向拆分：校验 2MB `MAPPED` SEPT/PAMT 后，替换为 512 个
连续、对齐的 4KB `MAPPED` 表项。

## 集成方式

VMM 控制面可链接 `tdx_audit` 静态库，或直接编译 `src/tdx_memory_audit.cpp` 并添加
`include` 路径。每次准备向 TDX Module 下发操作前调用对应 `TdxMemoryAuditor`
方法；只有 `AuditResult::ok()` 为真时才调用真实 SEAMCALL。审计器维护的状态可由
VMM 从权威 PAMT/SEPT 快照初始化，也可作为操作前的参考状态机逐步提交。
