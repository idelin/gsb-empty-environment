# RMP Audit Core — AMD SEV-SNP RMP 核验模块（C++17）

面向机密计算宿主机 VMM 的 Reverse Map Table（RMP）核心审计库。在向硬件提交
`RMPUPDATE`、`PVALIDATE`、`RMPADJUST` 等页状态变更之前，模块：

- 按固定 16 字节小端二进制布局解析 RMP 表项（`Assigned` / `PageSize` /
  `Immutable` / `ASID` / `GPA` / `Validated` / `VMPL0–3` 权限矩阵 / 保留位）；
- 维护 `PFN → ASID` 与 `(ASID, GPA) → PFN` 双向映射及 2MB 大页覆盖区间不变量；
- 对三类命令执行严格状态机校验，阻断物理页别名、2MB/4KB 尺寸混淆拆分、
  Hypervisor 伪造 `Validated`、`Immutable` 固件/VMSA 页覆盖、低 VMPL 越权、
  以及已验证页未经 Guest 撤销即重映射等攻击。

零第三方依赖，仅使用标准 C++17；在
`-Wall -Wextra -Wconversion -Werror` 下零警告编译通过，自带 13 个测试用例、
197 项断言并注册为 CTest。

## 目录结构

```
include/rmp_audit/
  rmp_error.hpp     # RmpStatus 错误码、AuditResult 裁决类型
  rmp_entry.hpp     # 16 字节线格式常量、RmpEntry、编解码/结构校验接口
  rmp_auditor.hpp   # RmpAuditor：双向映射 + RMPUPDATE/PVALIDATE/RMPADJUST 网关
src/
  rmp_error.cpp     # 错误码名称
  rmp_entry.cpp     # 小端编解码、保留位/编码/对齐校验
  rmp_auditor.cpp   # 影子 RMP、不变量检查、命令状态机
tests/
  test_rmp_audit.cpp# 零依赖单元测试（自研 CHECK 宏 + main 运行器）
examples/
  rmp_audit_demo.cpp# VMM 集成视角的生命周期与攻击拦截演示
CMakeLists.txt      # rmp_audit 静态库 + 测试 + 演示 + CTest
```

## 16 字节线格式

RMP 以宿主 PFN 为表索引，每个槽位 16 字节，小端序。本模块规定并审计的规范布局：

| 偏移 | 长度 | 字段 | 说明 |
| --- | --- | --- | --- |
| 0 | 1 | `flags` | bit0 `Assigned`；bits[2:1] `PageSize`（`0b00`=4KiB，`0b01`=2MiB，其余非法）；bit3 `Immutable`；bit4 `Validated`；bits[7:5] 保留必须为 0 |
| 1 | 1 | VMPL 权限 | 低 nibble = VMPL0 掩码，高 nibble = VMPL1 掩码 |
| 2 | 1 | VMPL 权限 | 低 nibble = VMPL2 掩码，高 nibble = VMPL3 掩码 |
| 3 | 1 | 保留 | 必须为 0 |
| 4–7 | 4 | `ASID` | u32 LE；已分配表项 ASID 不得为 0 |
| 8–15 | 8 | `GPA` | u64 LE；4KiB 项要求 4KiB 对齐，2MiB 项要求 2MiB 对齐 |

每个 VMPL 权限 nibble 定义 bit0=Read、bit1=Write、bit2=Execute，bit3 为保留位
（必须为 0）。2MiB 表项的 PFN 还必须满足 `PFN % 512 == 0`（一个 2MiB 区等于
512 个 4KiB 帧）。

## 审计模型与安全策略

- `RmpAuditor` 持有提交后的影子 RMP：`entries_`（按大页基址 PFN 索引的逻辑表项）、
  `frame_owner_`/`frame_base_`（展开到每个 4KiB 帧的 PFN→ASID/表项基址）、
  `gpa_to_pfn_`（`(ASID,GPA)→PFN`）。
- 所有网关方法“先校验、后提交”：任一规则失败即返回带 `RmpStatus` 与上下文
  详情的 `AuditResult`，影子状态不发生任何修改；批量 `load_rmp_image` 先在
  候选状态中构建全部映射，整幅镜像通过后才整体替换，失败时保留旧状态。
- `RMPUPDATE Assign` 额外强制： proposed 项必须 `Assigned=1` 且
  `Validated=0`（Hypervisor 永远不能置验证位）；目标帧区间不得与现有分配重叠，
  否则按情形返回 `PfnAliasedToOtherAsid` / `GpaMappedToMultiplePfns` /
  `HugePageSubpageSplit` / `HugePageRegionOverlap` / `AssignmentSlotOccupied`；
  命中 `Immutable=1` 表项一律 `ImmutableWriteDenied`；命中 `Assigned=1 &&
  Validated=1` 的现有表项且未携带 Guest 撤销通知时返回
  `ValidatedRemapWithoutRevoke`。
- `RMPUPDATE Reclaim` 禁止回收 Immutable 页；对仍 Validated 的页要求 Guest
  撤销（`PVALIDATE(invalidate)` 已清位，或请求显式携带
  `guest_revoke_notified=true` 的 VMM 握手凭证）。
- `PVALIDATE` 是唯一合法的 `Validated` 状态入口：validate/invalidate 必须与当前
  位态形成合法翻转，重复转换返回 `InvalidPvalidateTransition`。
- `RMPADJUST` 实施两条策略：(1) 权限只能收紧——新掩码必须是当前掩码的按位子集，
  否则 `VmplPermissionWidening`；(2) 授权顺序——VMPL 编号 0（最高）到 3（最低），
  仅当 `requester_vmpl < target_vmpl`（严格更高特权级）时允许改写目标掩码，
  因此低 VMPL 修改高特权 VMPL 或修改自身（自我提权）一律
  `VmplAuthorityViolation`；VMPL 下标越界返回 `VmplIndexOutOfRange`。

## 快速集成

```cpp
#include "rmp_audit/rmp_auditor.hpp"

using namespace rmp_audit;

RmpAuditor auditor;  // VMM 内常驻的影子 RMP + 策略网关

RmpEntry entry{};
entry.pfn = 4096;
entry.asid = 1;
entry.gpa = 0x01000000ULL;
entry.assigned = true;
entry.vmpl_perm[0] = static_cast<std::uint8_t>(kVmplPermRead |
                                               kVmplPermWrite);

RmpUpdateRequest assign{RmpUpdateOp::Assign, /*pfn=*/4096, entry,
                        /*guest_revoke_notified=*/false};
AuditResult verdict = auditor.rmp_update(assign);
if (!verdict.ok()) {
    // 阻断本次 RMPUPDATE 提交，记录 status_name(verdict.code) 与 detail。
}

// Guest 验证 / 撤销验证 / VMPL 收紧同样在提交硬件指令前过网关：
auditor.pvalidate(PvalidateRequest{/*asid=*/1, /*gpa=*/0x01000000ULL,
                                   /*validate=*/true});
auditor.rmp_adjust(RmpAdjustRequest{1, 0x01000000ULL,
                                    /*requester_vmpl=*/0,
                                    /*target_vmpl=*/1,
                                    /*new_perm=*/kVmplPermRead});

// 也可直接审计一整幅从硬件/内存读取的 RMP 镜像（槽号即 PFN）：
std::vector<std::uint8_t> image(/*pfn_count*/ 1024 * kRmpEntryWireSize);
AuditResult image_verdict = auditor.load_rmp_image(image);
```

`examples/rmp_audit_demo.cpp` 演示了完整合法生命周期与全部典型攻击的裁决输出。

## 构建与测试

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

不依赖 CMake 的严格标志直接编译（与验收要求一致）：

```bash
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  tests/test_rmp_audit.cpp src/rmp_error.cpp src/rmp_entry.cpp \
  src/rmp_auditor.cpp -o rmp_audit_tests
./rmp_audit_tests
```

测试二进制返回非零即表示有用例失败；CTest 包含 `rmp_audit_tests` 与
`rmp_audit_demo` 两个用例。

> 环境备注：在精简的 macOS CommandLineTools 容器中，`/usr/bin/ar`、
> `/usr/bin/ranlib` 是依赖 `xcode-select`/`xcrun` 的 shim，可能报
> “No developer tools were found”。`CMakeLists.txt` 会在检测到该 shim 且
> `/Library/Developer/CommandLineTools/usr/bin/ar` 真实存在时自动回退；也可手动
> 传入 `-DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar
> -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib`。

## 需求覆盖矩阵

| 题目要求 | 实现位置 | 覆盖测试 |
| --- | --- | --- |
| 16 字节布局解析全部字段与保留位 | `src/rmp_entry.cpp` `decode_rmp_entry` / `encode_rmp_entry` | `wire_layout_binary`、`wire_rejects_reserved_bits` |
| 拒绝保留位非零 / 非法 PageSize / 2MB 对齐缺失 | `validate_entry_shape` + 解码内检查 | `wire_rejects_reserved_bits`、`wire_rejects_bad_pagesize_and_alignment` |
| 每 PFN 最多归属一个有效 ASID | `frame_owner_` 区间展开 + `check_placement` | `cross_asid_pfn_alias_blocked`、`image_load_and_corruption_rollback` |
| `(ASID,GPA)→PFN` 双向映射不变量 | `gpa_to_pfn_` / `entry_at_gpa` | `cross_asid_pfn_alias_blocked`（同键多 PFN） |
| 同 PFN 跨 ASID 别名拦截 | `rmp_update` + `check_placement` | `cross_asid_pfn_alias_blocked` |
| 2MB 内部 4KB 子页拆分别名 / 尺寸冲突 | 512 帧区间占用与尺寸分类 | `2m_4k_mixed_size_conflict`、`normal_2m_allocation_and_tightening` |
| 阻断 HV 直接置 `Validated=1` | `rmp_update` 的 `HvSetValidatedBit` | `hv_cannot_forge_validated`（含原始字节伪造） |
| 阻断 Immutable 页覆盖写 | `rmp_update` Assign/Reclaim 前置守卫 | `immutable_page_protection` |
| 阻断低 VMPL 改高特权/自身权限与权限放宽 | `rmp_adjust` 授权序 + 子集校验 | `low_vmpl_privilege_escalation_blocked` |
| 已验证 Assigned 页未通知 Guest 撤销不得重映射 | `rmp_update`/`rmp_update(Reclaim)` 守卫 + PVALIDATE 撤销生命周期 | `validated_remap_requires_revoke`、`normal_4k_lifecycle_and_vmpl_tightening` |
| 正常 4KB/2MB 分配与 VMPL 收紧 | 全命令链路 | `normal_4k_lifecycle_and_vmpl_tightening`、`normal_2m_allocation_and_tightening` |
| 批量镜像审计与失败回滚 | `load_rmp_image` 候选状态提交 | `image_load_and_corruption_rollback` |

## 设计说明

- 模块是“策略网关 + 影子状态”：VMM 在调用真实 RMP 管理路径前调用对应方法；
  `Ok` 表示该转换符合全部核验规则且影子状态已提交，`非 Ok` 表示必须丢弃该命令。
  若 VMM 另有独立的 RMP 镜像来源，可周期性调用 `load_rmp_image` 做整表审计。
- 错误码保持稳定（`RmpStatus` 枚举），便于 VMM 映射到审计日志、告警与
  GHCB/管理接口错误码；`AuditResult::detail` 携带 PFN/ASID/GPA 上下文。
- 不使用异常作为控制流、不依赖第三方库、不做动态加载；映射容器使用标准
  `unordered_map` 并对 `(ASID,GPA)` 键做了混合哈希，适合集成进长期运行的 VMM。
