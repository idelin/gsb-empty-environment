# VT-d 4.0 Scalable Mode SVA 隔离核验库

`vtd_sva_checker` 是一个零外部依赖的 C++17 静态库，用于在把 SVA PCIe
设备直通给虚拟机之前，核验 Intel VT-d 4.0 Scalable Mode 的原始小端
Root/Context/PASID/SLPT 结构。库不访问 `/dev/mem`，也不依赖操作系统；
物理内存通过 `vtd::Config::read_memory` 回调注入，适合嵌入 VMM。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库和测试均按 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译
（MSVC 下使用 `/W4 /WX`）。

公共头文件：

- `include/vtd/sva_checker.hpp`
- `include/vtd_sva_checker.hpp`（兼容转发头）

静态库目标：`vtd_sva_checker`。

## 核验范围

- 128 位 Scalable Root Entry：
  - `LP/UP` 存在位；
  - `LCTP/UCTP` 4 KiB 对齐、HAW 越界；
  - bits 11:1 保留位与非存在条目非零字段。
- 256 位 Scalable Context Entry：
  - `P/FPD/T/PRE/PDTS/PASIDDIRPTR`；
  - present 条目要求 `PRE=1`、`T=00`；
  - `PDTS` 编码的目录大小；
  - `RID_PASID` 目录索引范围，可选要求对应 PTE 存在；
  - `DTE` 保留 qword、`RID_PASID` 保留位。
- 两级 PASID 表：
  - 20 位 PASID 按 `PASID[19:6]` 索引 64 位 PDE，按 `PASID[5:0]`
    索引 512 位 PTE；
  - PDE `P/FPD/保留位/指针对齐/HAW`；
  - PTE `AW` 仅允许 48 位（4 级）或 57 位（5 级）；
  - `PGTT=100b` Pass-through 明确拒绝；仅接受 secondary-only
    `010b` 与 nested `011b`；
  - 16 位 `DID` 跨租户别名冲突；
  - PTE 中 snoop/memory-type 等其他保留字段必须为零。
- 4 级/5 级 Second-Stage 页表：
  - 4 KiB/2 MiB/1 GiB 叶子；
  - 超级页尺寸对齐与 HAW 末端越界；
  - 路径 R/W 权限交集，拒绝 `W=1,R=0`；
  - level-1 4 KiB 叶子、level-2 2 MiB 叶子、level-3 1 GiB 叶子；
  - `Snoop` bit 11 与旧 `TM` bit 62；默认要求为零；
  - 活动路径页表环路检测；
  - 最大表读取数/映射数限制，防止恶意全填充页表拖垮核验器。

所有结构都按原始小端字节显式解码，不依赖主机端结构体布局。

## 租户与宿主策略

`Config::owned_regions` 描述每个 HPA 区间的租户和 R/W 权限，
`Config::device_tenants` 描述 BDF 归属，`Config::pasid_tenants` 可进一步
覆盖某个 `(BDF, PASID)` 的租户归属。只要提供了任一 owned region，
每个叶映射都必须被所属租户的可读区间完整覆盖；需要写权限时还必须被
可写区间完整覆盖，并且不得与其它租户的 owned region 重叠。

`Config::reserved_regions` 描述宿主保留物理页，任何叶映射与之重叠都会
产生 `host_reserved_overlap`。

## 使用示例

```cpp
#include "vtd/sva_checker.hpp"

vtd::Config config;
config.root_table_base = root_table_hpa;
config.host_address_width = 52;
config.devices = {vtd::Bdf(0x00, 0x02, 0x00)};
config.read_memory = [&](vtd::PhysAddr address, std::uint8_t* dst,
                         std::size_t size) {
    return vmm_read_physical(address, dst, size);
};

// 该设备属于 tenant 7，只能访问这两段宿主内存。
config.device_tenants = {{config.devices.front(), 7}};
config.owned_regions = {
    {0x100000000ull, 0x140000000ull, 7, true, true},
    {0x200000000ull, 0x210000000ull, 7, true, false},
};
config.reserved_regions = {{0x138000000ull, 0x13c000000ull}};

vtd::Validator validator(config);
vtd::Report report = validator.validate();
if (!report.ok()) {
    for (const auto& diagnostic : report.diagnostics) {
        vmm_log(vtd::to_string(diagnostic.code), diagnostic.detail);
    }
    return false;
}

// report.mappings: 每个 (BDF, PASID) 合并后的可达 HPA 区间表。
```

`validate()` 在 `devices` 为空时扫描全部 256 条总线 × 256 个 devfn；
也可以使用 `validate_device(bdf)` 和 `validate_pasid(bdf, pasid)` 做定向
核验。跨设备 DID 别名检查应使用 `validate()` 或一次提供多个 BDF。

诊断和映射区间在返回前均确定性排序；相邻且权限相同的 HPA 区间会合并，
重叠区间按 R/W 能力并集精确切分。

## 严格性说明

- context-level `T != 00b` 被拒绝，防止从 context 层绕过第二阶段转换。
- 仅接受 `PGTT=010b` 和 `PGTT=011b`；`001b` 没有宿主第二阶段映射，
  `100b` 为 Pass-through，`000b/101b/110b/111b` 为保留。
- 默认拒绝 SLPT `Snoop` 位；如平台明确允许 snoop，可设置
  `Config::allow_snoop=true`。
- 默认不强制 `RID_PASID` 对应 PTE 存在，因为无 PASID 请求可能被配置为
  fault；需要时设置 `Config::require_rid_pasid=true`。

## 测试覆盖

`tests/test_sva_checker.cpp` 包含：两级 PASID 表、5 级 SLPT、2 MiB/1 GiB
超级页、PGTT Pass-through 拦截、跨租户 DID 别名、1 GiB 跨界越权、宿主
保留区间、PASID/Context 保留位、Snoop/TM、页表环路、PRE/RID_PASID、
HAW 越界、4 KiB 指针对齐、R/W 路径交集、定向 PASID 核验与诊断确定性。
