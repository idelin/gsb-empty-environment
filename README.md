# SEV-SNP RMP / NPT / VMPL Audit Library

`sev_snp_audit` 是一个零第三方依赖的 C++17 静态库，用于独立审计 AMD SEV-SNP
快照中的 RMP 表、机密 NPT 映射、VMPL 0–3 权限和页状态跃迁日志。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标为 `sev_snp_audit::sev_snp_audit`，默认启用
`-Wall -Wextra -Wconversion -Wsign-conversion -Werror`。如果系统归档器是不可用的
Xcode shim，可在配置时显式指定可用工具：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## 128 位 RMP 快照格式

库消费平台无关的小端 16 字节审计快照。该格式显式保存硬件 RMP 语义字段和四个
VMPL 权限字节：

| 字节 | 内容 |
| --- | --- |
| 0–1 | 标志位：bit0 `Assigned`，bit1 `PageSize`，bit2 `Immutable`，bit3 `Validated`，bit4 `VMSA`，其余保留 |
| 2–3 | ASID 低 16 位，小端 |
| 4 | VMPL0 权限位 |
| 5 | VMPL1 权限位 |
| 6 | ASID 高 4 位（低 nibble），高 nibble 保留 |
| 7 | 保留，必须为零 |
| 8–12 | GPA 帧号低 39 位，小端；GPA = 帧号 × 4 KiB |
| 13 | 保留，必须为零 |
| 14 | VMPL2 权限位 |
| 15 | VMPL3 权限位 |

VMPL 权限字节：bit0 Read、bit1 Write、bit2 User Execute、
bit3 Supervisor Execute、bit4 Shadow Stack，bit5–7 保留。
`PageSize=0` 表示 4 KiB，`PageSize=1` 表示 2 MiB。

## API 概览

- `parse_rmp_entry`：解析并校验一条 16 字节 RMP 记录。
- `parse_rmp_table`：从连续 RMP 快照构造带 SPA 的 `RmpTable`。
- `audit_rmp_table`：校验 RMP 状态机、保留位和 2 MiB / 512 项组一致性。
- `audit_npt_mappings`：校验多 ASID NPT 与 RMP 的 ASID/GPA/SPA 双射关系。
- `audit_vmpl_permissions`：校验 VMSA 写保护和低 VMPL 对高特权代码页的写权限。
- `audit_transition_log`：重放 `RMPUPDATE`、`PVALIDATE`、`RMPADJUST` 事件。
- `audit_snapshot`：执行上述全部审计并聚合 `AuditIssue`。

所有审计函数都返回 `AuditReport`，通过 `ok()` 判断是否通过，通过
`issues()` 获取结构化错误码、地址、ASID、VMPL 和记录索引。

## 安全不变量

- 2 MiB RMP 主表项必须 2 MiB 对齐，且后续 511 个子项不得保留 `Validated`、
  GPA、ASID、VMSA 或不可变状态，也不得被其他 ASID 抢占。
- 机密 NPT 映射的 SPA 必须已分配、已验证，RMP ASID/GPA 必须与 NPT 完全一致。
- 同一 `(ASID, GPA)` 不能映射多个 SPA；同一机密 SPA 不能由多个 GPA 或 ASID 映射。
- 共享（C-bit 清零）NPT 映射不能别名到已分配的机密 RMP 页。
- `Immutable` 页不能以可写或 VMSA 方式映射；VMSA 页必须已验证且任何 VMPL 都不可写。
- VMPL 1–3 不能获得 VMPL0 可执行代码页的写权限。
- 已验证页重分配到新 ASID 前必须先经过 `PVALIDATE(validate=false)`。
- 非 VMPL0 发起的 `RMPADJUST` 只能收敛权限，不能新增任何权限位。

## 测试覆盖

`tests/sev_snp_audit_tests.cpp` 使用轻量断言框架，无第三方测试依赖，覆盖：

- 2 MiB RMP 分裂残留 `Validated` 和跨 ASID 子页抢占。
- NPT/RMP GPA 失配、跨 ASID 物理页窃取、GPA/SPA 双重映射和共享别名。
- 未验证页注入、不可变页可写映射、VMSA 可写劫持。
- VMPL 越权写 VMPL0 代码页和非 VMPL0 权限提升。
- 合法 `RMPUPDATE → PVALIDATE → RMPADJUST`、失效后重分配和重放攻击。
