# ept_verifier — Intel EPT 提交前核验库（C++17，零依赖）

面向云虚拟化 Hypervisor / VMM 内存管理器的纯 C++17 静态核验库。在提交租户虚拟机
Intel Extended Page Tables（EPT）变更前，直接解析原始 4 KiB EPT 页表页字节数组，
阻断页表配置违例、跨级大页别名（HPA alias）与宿主机 MMIO / 保留内存越权映射，
并审计 MBEC / W^X 与 SPP 子页写权限策略。

- 纯 C++17，无任何外部依赖，不做 I/O、不抛异常跨越审计边界。
- 编译门禁：`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警（CI 与本地均已验证）。
- 支持 4 级（PML4 根）与 5 级（PML5 根）EPT；展开 4 KiB / 2 MiB / 1 GiB 叶子映射。
- 自带零依赖单元测试（17 个用例、200+ 断言），已注册 CTest；附带可运行嵌入示例。

## 目录结构

```
include/ept_verifier/ept_verifier.hpp   # 公共 API（唯一需要包含的头）
include/ept_verifier.hpp                # 伞形头（#include "ept_verifier.hpp"）
src/ept_verifier.cpp                    # 解析器 / 遍历器 / 重叠审计 / 策略审计
tests/test_ept_verifier.cpp             # 单元测试（自带极简 runner）
examples/embed_example.cpp              # 嵌入用法 smoke 示例
CMakeLists.txt                          # 静态库 ept_verifier + ept_tests + ept_example
```

## 构建与测试

```bash
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/ept_tests          # 直接运行测试（返回 0 表示全部通过）
./build/ept_example        # 嵌入示例，合规场景输出 audit verdict: PASS
```

不使用 CMake 时，可用任务要求的精确标志直接编译：

```bash
# 库 + 单元测试一体编译
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  src/ept_verifier.cpp tests/test_ept_verifier.cpp -o ept_tests

# 嵌入示例（使用伞形头）
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  examples/embed_example.cpp src/ept_verifier.cpp -o ept_example
```

> macOS 环境说明：若 `/usr/bin/ar`、`/usr/bin/ranlib` 是依赖 `xcode-select`/`xcrun`
> 的 shim 且本机未配置活跃开发者目录，CMake 会自动优先使用
> `/Library/Developer/CommandLineTools/usr/bin/ar|ranlib`；也可用
> `-DCMAKE_AR=... -DCMAKE_RANLIB=...` 显式指定。Linux 上使用系统 `ar`，不受影响。

## 快速上手

```cpp
#include "ept_verifier.hpp"
using namespace eptv;

// 1) 把 VMM 捕获到的原始 4KiB EPT 页装入 PageSource（HPA -> 4096 字节）
auto pages = std::make_shared<MemoryPageSource>();
pages->add_page(root_hpa, root_bytes, 4096);
pages->add_page(pml4_hpa, table_bytes, 4096);
// ... 所有可达页（PML5/PML4/PDPT/PD/PT）

// 2) 可选：为 SPP=1 的 4KiB 页提供 128 字节子页权限掩码
auto spp = std::make_shared<InMemorySppProvider>();
SppMask mask{}; mask.bytes[0] = 0x01;
spp->set(tenant_id, gpa_4k_base, mask);

TenantEpt tenant;
tenant.tenant_id = 1;
tenant.root_level = Level::Pml4;   // 或 Level::Pml5
tenant.root_hpa = root_hpa;
tenant.pages = pages;
tenant.spp = spp;                  // 可选

PolicyConfig config;                // 默认开启全部检查 + APIC/IOAPIC/IOMMU 区间
config.protected_ranges.push_back(
    MemoryRange{0x80000000ULL, 0x200000ULL, "host-reserved-RAM"});

AuditReport report = audit_tenant(tenant, config);   // 单租户
// 多租户统一审计（跨租户 HPA 别名）：
// AuditReport report = audit_all({tenant_a, tenant_b}, config);

if (!report.ok()) {                 // 存在 Error 级 Issue（Warning 不阻断）
  for (const Issue& issue : report.issues)
    std::printf("[%s] %s tenant=%u gpa=0x%llx hpa=0x%llx: %s\n",
                issue.severity == Severity::Error ? "ERROR" : "WARN",
                issue.code_name.c_str(), issue.tenant_id,
                (unsigned long long)issue.gpa,
                (unsigned long long)issue.hpa, issue.message.c_str());
  // 阻断 EPT 提交
}
```

也可以只解析单个原始页做离线检查：

```cpp
PageParseResult parsed = parse_ept_page(bytes, 4096, Level::Pt, page_hpa);
for (const auto& entry : parsed.entries) { /* entry.r/w/x/xu/memory_type/... */ }
```

VMM 集成时实现 `PageSource`（按 HPA 返回原始 4096 字节）与 `SppMaskProvider`
（按 `(tenant, GPA 4K 基址)` 返回 128 字节掩码）两个接口即可对接自有内存管理器。

## EPT 条目位编码（按 Intel SDM Vol.3C Ch.28）

| 位 | 字段 | 本库解析/校验 |
| --- | --- | --- |
| 0 | R 读 | `EntryView.r`；`R=0,W=1` 判 `ILLEGAL_R0_W1` |
| 1 | W 写 | `EntryView.w` |
| 2 | X 执行（MBEC 开启时为超级用户执行） | `EntryView.x`；`W&X` 判内核 W^X |
| 5:3 | EPT Memory Type（0=UC,1=WC,6=WB，其余保留） | `memory_type`；叶子非法值 `INVALID_LEAF_MEMORY_TYPE`；非叶子该字段必须为 0，否则 `NONLEAF_MEMORY_TYPE_SET` |
| 6 | IPAT（Ignore PAT） | `ipat`；非叶子置位按保留位处理 |
| 7 | PS 页大小 | `ps`；PD=2MiB、PDPT=1GiB；PML5/PML4 置位 `PS_INVALID_AT_LEVEL`；PT 中为 ignored |
| 8 / 9 | A / D | `accessed` / `dirty`（按 EPTP bit6 的 A/D 使能语义解析） |
| 10 | XU（MBEC 用户态执行） | `xu`；`W&XU` 判用户 W^X；MBEC 关闭时 XU 告警 |
| 11 | 保留 | 置位即 `RESERVED_BITS_SET` |
| 12..N-1 | 物理地址字段 | 叶子按 4K/2M/1G 自然对齐校验，违例 `LARGE_PAGE_MISALIGNED` |
| 61 | SPP（Sub-Page Write Permission） | `spp`；仅允许 PT 4K 叶子；SPP+W=1 判 `SPP_MASK_ON_WRITABLE_PAGE` |
| 62 及其余高位 | 保留（基线 52 位 PA） | 非零即 `RESERVED_BITS_SET` |
| 63 | SVE（Suppress #VE） | `sve`（架构定义位，不判保留） |

> SPP 位位置依据 Intel SDM 与 Intel SPP/SPPT 实现（EPT 叶子条目 bit 61；
> SPPT 为类 EPT 的多级表，叶子含 128 字节粒度（每 128B 子页 1 位）写权限位图）。
> 本库按任务给定的简化审计模型把 SPP 掩码建模为 128 字节、每字节对应一个 32B
> 子区间的写使能掩码；核心强制不变量是“该掩码仅在 EPT `W=0` 的页上生效”。

## 审计规则与诊断码

| 需求 | 诊断码 | 触发条件 |
| --- | --- | --- |
| 1. 条目严格解析 | `ILLEGAL_R0_W1` | 任意层级条目 `R=0,W=1` |
| 1. 保留位/类型 | `RESERVED_BITS_SET` / `NONLEAF_MEMORY_TYPE_SET` / `INVALID_LEAF_MEMORY_TYPE` / `PS_INVALID_AT_LEVEL` | 保留位非零；非叶子 MT/IPAT 非零；叶子 MT 为保留编码；PS 出现在 PML5/PML4 |
| 1. 大页对齐 | `LARGE_PAGE_MISALIGNED` | PD PS=1 的 2MiB 基址 bit20:12 非零；PDPT PS=1 的 1GiB 基址 bit29:12 非零 |
| 2. MMIO/保留区间 | `PROTECTED_RANGE_MAPPED` | 展开映射 HPA 区间与 `PolicyConfig.protected_ranges` 重叠；默认含 Local APIC `0xFEE00000`、IOAPIC `0xFEC00000`、Intel VT-d/IOMMU `0xFED90000` 寄存器页 |
| 2. HPA 别名冲突 | `HpaAliasWxConflict` | 同一 HPA 4K 帧被两个不同 GPA（同租户或跨租户）映射，且一处 W=1、另一处 X/XU=1，构成 W^X 绕过 |
| 2. 别名权限不一致 | `HpaAliasRightsMismatch` | 别名权限集（R/W/X/XU）不同；默认 Error，`reject_any_alias_rights_mismatch=false` 降级 Warning |
| 3. 内核 W^X | `KERNEL_WRITABLE_EXECUTABLE` | 叶子 `W=1 && X=1` |
| 3. 用户 W^X / MBEC | `USER_WRITABLE_USER_EXECUTABLE` | 叶子 `W=1 && XU=1` |
| 3. MBEC 控制状态 | `XU_WITHOUT_MBEC`（Warning） | `mbec_enabled=false` 时出现 XU=1 |
| 3. SPP 掩码前提 | `SPP_MASK_ON_WRITABLE_PAGE` / `SPP_ON_UNSUPPORTED_ENTRY` / `SPP_MASK_MISSING`（Warning） | SPP 页 `W=1`；SPP 用于非 4K 叶子；`W=0` 但未提供掩码 |
| 基础设施 | `TRUNCATED_PAGE` / `PAGE_UNAVAILABLE` / `NULL_PAGE_SOURCE` | 字节数组非 4096；引用页缺失；未提供 PageSource |

所有检查均可通过 `PolicyConfig` 开关单独关闭/降级；`AuditReport::ok()` 仅在存在
Error 级问题时返回 false，Warning 不阻断（但会在报告中列出）。

## 测试覆盖（`tests/test_ept_verifier.cpp`）

| 测试用例 | 对应任务要求 |
| --- | --- |
| `compliant_4level_mbec` | 合规 4 级 EPT：内核 R-X / 内核 R-W / 用户 R-XU（MBEC）/ 用户 R-W + 对齐 2MiB；零问题、映射数与遍历页数断言 |
| `r0_w1_rejected` | `R=0,W=1` 违例（树遍历 + 原始页解析两条路径） |
| `2m_4k_alias_wx_collision` | 2MiB 大页（GPA 0→HPA 0x200000，R-X）与 4KiB 子页（GPA 0x200000→HPA 0x201000，R-W）物理别名碰撞，报 `HPA_ALIAS_WX_CONFLICT` |
| `host_mmio_ranges_blocked` | IOMMU `0xFED90000` / APIC `0xFEE00000` / IOAPIC `0xFEC00000` 映射拦截 + VMM 自定义保留区间 |
| `unaligned_1gb_rejected` / `unaligned_2m_rejected` / `aligned_1gb_accepted` | 未对齐 1GiB（bit12）与 2MiB（bit20）拒绝；正确对齐 1GiB 放行 |
| `mbec_wx_policy` | 内核 W+X、用户 W+XU 拦截；MBEC 关闭时 XU 告警 |
| `spp_mask_policy` / `spp_on_large_page_rejected` | 128 字节 SPP 掩码与 `W=0` 前提、缺失掩码告警、掩码语义、SPP 不得用于大页 |
| `pml5_root_supported` | PML5→PML4→PDPT→PD→PT 五级遍历与 GPA/HPA 追踪 |
| `cross_tenant_alias` / `identical_rights_alias_allowed` | 跨租户同 HPA W^X 别名拦截；同权限共享别名不误报 |
| `parse_raw_page_and_reserved_bits` | 原始字节数组 LE 解析、全部字段解码、截断/空输入、bit11/bit62 保留位、非叶子 MT |
| `missing_page_reporting` / `alias_policy_config` / `memory_range_helpers` | 缺页诊断、别名策略开关、区间重叠工具 |

## 设计说明与边界

- **静态审计而非硬件仿真**：库按任务定义的策略核验配置合法性与安全不变量；
  EPT 权限在真实硬件上沿层级按位与合并，本库对叶子映射执行策略检查，同时对
  每一层条目做编码合法性校验。
- **确定性输出**：所有问题携带稳定 `IssueCode`、`code_name`、租户、层级、
  条目索引、原始条目值、GPA/HPA 与人类可读消息，便于 VMM 日志与阻断决策。
- **可嵌入**：核心为静态库 `ept_verifier`（目标别名 `eptv::ept_verifier`，
  PUBLIC 头目录 `include/`，开启 PIC），无全局状态、无异常逃逸、无第三方依赖；
  内存管理器只需实现 `PageSource` / `SppMaskProvider` 两个接口。
- 已用 Apple Clang 21（`-std=c++17 -Wall -Wextra -Wconversion -Werror`）
  完成零告警构建、204 项断言全通过、CTest 2/2 通过，并经
  `-fsanitize=address,undefined` 运行无报告。
