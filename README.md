# RISC-V IOMMU 静态隔离核验库

面向 RISC-V 虚拟化宿主机准入/快照审计的 C++17 静态库。库不依赖第三方组件，通过调用方提供的物理内存读取回调，对 IOMMU 硬件配置快照执行 fail-closed 静态隔离核验。

## 交付内容

| 路径 | 说明 |
| --- | --- |
| `include/rviommu/audit.h` | 公共 API、策略模型、错误码与报告结构 |
| `src/audit.cpp` | DDT/DC/PDT/PC/G-stage/MSI 解析与隔离核验实现 |
| `tests/audit_test.cpp` | 无第三方依赖的单元测试与恶意拓扑构造器 |
| `CMakeLists.txt` | 静态库、CTest、严格告警构建配置 |

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库与测试均以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。也可以直接手工编译：

```sh
c++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
    -Iinclude src/audit.cpp tests/audit_test.cpp -o audit_tests
./audit_tests
```

## API 用法

```cpp
#include "rviommu/audit.h"

rviommu::AuditConfig config;
config.ddtp = ddtp_snapshot;             // 原始 ddtp 寄存器快照
config.extended_dc = true;               // 64 字节扩展 DC
config.host_metadata_regions = {
    {0x8000'0000ULL, 0x0100'0000ULL},    // DDT/PDT/G-stage/MSI 表页保护区
};
config.host_protected_regions = {
    {0x5000'0000ULL, 0x0100'0000ULL},    // 设备 DMA 不得触达的宿主内存
};
config.host_imsic_pages = {0x7000'0000ULL};
config.isolation_groups = {
    {10, {{0x1'0000'0000ULL, 0x20'0000ULL}}, {0x1'0010'0000ULL}},
    {20, {{0x2'0000'0000ULL, 0x20'0000ULL}}, {0x2'0010'0000ULL}},
};
config.devices = {
    {1, 10, true, true, false},          // device_id, group, whitelisted, trusted, allow_bare
    {2, 20, true, false, false},
};

const rviommu::AuditReport report = rviommu::audit(
    config,
    [&](std::uint64_t pa, void* dst, std::size_t len) {
        return read_physical_memory(pa, dst, len);
    });

for (const auto& issue : report.issues) {
    log(rviommu::to_string(issue.code), issue.device_id, issue.isolation_group,
        issue.address, issue.detail);
}
```

`AuditReport::ok()` 仅在所有检查通过时为真。报告同时给出 `valid_dcs`、`valid_pcs`、`gstage_leaves`、`msi_ptes`、`metadata_pages` 和 `directory_entries` 统计。

## 策略模型

- `host_metadata_regions` 为必填项；为空时直接 fail-closed。DDT、PDT、G-stage PTE 表页和 MSI 页表页必须完全落在该区域内。
- `host_protected_regions` 中的宿主内存不得被任何 G-stage 叶子映射覆盖。
- `IsolationGroupPolicy::authorized_spa` 是该隔离组可达 SPA 的白名单。每个 G-stage 叶子区间必须被白名单区间并集 100% 覆盖。
- `IsolationGroupPolicy::authorized_imsic_pages` 是该 VM/隔离组拥有的 IMSIC 中断文件页。MSI PTE 只能指向本组白名单页。
- `host_imsic_pages` 是宿主 M-mode/S-mode IMSIC 页，任何 MSI PTE 都不得指向这些页。
- 设备不在 `devices` 中，或 `whitelisted == false`，即视为非白名单设备。默认 `scan_unlisted_devices == true`，DDT 全量扫描发现的未登记有效 DC 会被拒绝。
- `allow_bare_iohgatp` 仅对显式白名单设备生效；`trusted` 仅控制 `tc.EN_ATS` 是否放行。
- `max_directory_entries` 用于限制对抗性 3 级目录的最坏扫描量，超限报告 `WalkLimitExceeded`。

## 解析与核验范围

### DDTP / DDT / DC

- `ddtp.iommu_mode[3:0]` 支持 `2=1LVL`、`3=2LVL`、`4=3LVL`；`ddtp.PPN[53:10]`，保留位必须为零。
- DDT/PDT 非叶条目：`V[0]`、`PPN[53:10]`、`[9:1]` 与 `[63:54]` 保留位必须为零。
- 设备目录索引使用架构 DDI 划分：
  - 基础 DC：`DDI0=[6:0]`、`DDI1=[15:7]`、`DDI2=[23:16]`。
  - 扩展 DC：`DDI0=[5:0]`、`DDI1=[14:6]`、`DDI2=[23:15]`。
- 支持 32 字节基础 DC 与 64 字节扩展 DC；扩展 DC 的 `msiptp`、`msi_addr_mask`、`msi_addr_pattern`、保留字全部解析。
- DC 核验：`tc` 保留位、`ta.PSCID[31:12]`、`fsc`（PDTV 时解释为 `pdtp`，否则解释为 `iosatp`）、`iohgatp` 保留结构。
- 非白名单设备 `iohgatp.MODE == 0` 报告 `IohgatpBareForbidden`。
- 非受信任设备设置 `tc.EN_ATS` 报告 `AtsForbidden`。
- 同一 `GSCID` 跨隔离组复用报告 `IohgatpGscidConflict`；同一 `GSCID` 对应不同二阶段根表报告 `IohgatpGscidTableMismatch`。
- DDT 页与 PDT 页互相别名、目录页重复可达或跨角色复用均报告别名错误。

### PDT / PC

- `fsc.pdtp.MODE` 支持 `1/2/3` 级 PDT。
- 进程目录索引：`PDI0=[7:0]`、`PDI1=[16:8]`、`PDI2=[19:17]`。
- PC 为 16 字节：`ta.V[0]`、`ta.ENS[1]`、`ta.SUM[2]`、`ta.PSCID[31:12]`；`fsc.iosatp` 支持 Bare/Sv39/Sv48/Sv57。
- 有效 PC 的保留位、一级页表模式、PDT 页别名以及一级页表根页与 IOMMU 元数据页的别名均被核验。

### 二阶段 G-stage（Sv39x4 / Sv48x4）

- 仅接受 `iohgatp.MODE == 8 (Sv39x4)` 与 `9 (Sv48x4)`。
- `iohgatp.PPN[1:0] == 0`，即 16 KiB 对齐的 4 页根表；根表的 4 个页全部登记为元数据页。
- Sv39x4 根索引 11 位、共 3 级；Sv48x4 根索引 11 位、共 4 级；其余级 9 位。
- 逐 PTE 核验：`V==1`、`[63:54]==0`、拒绝 `R==0 && W==1`、非叶 `U==0`、叶子 `U==1`。
- 大页自然对齐：2 MiB（9 位 PPN）、1 GiB（18 位 PPN）、512 GiB（27 位 PPN）。
- 表页环、共享子表或与其它 IOMMU 元数据角色复用均报告别名错误。
- 每个叶子转换为半开 SPA 区间，执行白名单覆盖、宿主保护区重叠、元数据页重叠和跨隔离组重叠检查。

### MSI Flat 页表

- `msiptp.MODE` 支持 `0=Off`、`1=Flat`；Flat 表为 512 个 16 字节 MSI PTE，共 8 KiB，两页均登记为元数据页。
- `msiptp.PPN[43:0]` 为 4 KiB 粒度表基址，`[59:44]` 保留位必须为零。
- `msi_addr_mask` / `msi_addr_pattern` 仅允许使用当前 Sv39x4/Sv48x4 GPA 宽度内的位。
- MSI PTE：`V[0]`、`M[2:1]`；支持 `M==3`（基础转换）与 `M==1`（MRIF），拒绝其它 M 值及非零保留位。
- 目标中断文件页按 `PPN << 12` 提取，并与本组 IMSIC 白名单、宿主 IMSIC 页、其它组 IMSIC 页、宿主保护区和 IOMMU 元数据页逐项比对。

## 测试覆盖

`tests/audit_test.cpp` 提供 23 个场景，覆盖：

- 双隔离组、2 级 DDT、扩展 DC、PDTV/PC、Sv39x4、2 MiB 大页、Flat MSI 的完整合法通过。
- 基础 DC + 1 级 DDT、3 级 DDT、3 级 PDT、Sv48x4 1 GiB 大页、MRIF MSI。
- 非白名单设备 Bare `iohgatp` 直通。
- `iohgatp` 根表未按 16 KiB 对齐。
- `R=0,W=1` 非法二阶段 PTE。
- 双隔离组 2 MiB 大页重叠同一 SPA。
- 设备 G-stage 映射自身 DDT 页。
- 非受信任设备开启 `EN_ATS`。
- 跨组复用 `GSCID`。
- PDT 页别名 DDT 页。
- DDTE 保留位非零、DDT 页落在宿主机元数据保护区之外。
- 设备 DMA 与宿主保护区重叠。
- MSI PTE 指向另一组 IMSIC、宿主 IMSIC、IOMMU 元数据页。
- MSI 非法 M 值、保留位、超出 GPA 宽度的 mask/pattern。

## 说明与边界

- 本库只读取配置快照，不修改页表，也不依赖 IOMMU 硬件寄存器访问。
- 第一级页表只核验上下文中的模式、保留位和根页别名；不递归遍历客机第一级页表内容，因为任务关注的跨设备隔离由二阶段 G-stage 决定。
- MRIF MSI 的目标页按任务约定从 MSI PTE `PPN[53:10]` 提取，并额外校验第二双字保留位。
- 所有区间均为半开区间 `[base, base + size)`；溢出或空区间按策略错误拒绝。
