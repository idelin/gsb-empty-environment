# NVMe CMB / PMR 嵌入式工具库

零外部依赖的 C++17 单头文件实现，覆盖 NVMe 2.0 Controller Memory Buffer
（CMB）与 Persistent Memory Region（PMR）的寄存器解码、空间分配和故障状态机。

## 文件

- `include/nvme_cmb_pmr.hpp`：全部公共接口和实现。
- `tests/test_nvme_cmb_pmr.cpp`：无测试框架依赖的单元测试。
- `CMakeLists.txt`：INTERFACE 库、CTest 和安装规则。

## 构建

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试目标固定使用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## CMB 使用

寄存器按位显式解码，不依赖编译器位域布局：

```cpp
#include <nvme_cmb_pmr.hpp>

nvme::CmbConfig config = nvme::CmbConfig::from_registers(
    cmbloc_raw, cmbsz_raw, cmbmsc_raw);
nvme::CmbAllocator cmb(config);

auto result = cmb.allocate(nvme::CMB_WRITE_DATA, 4096, 4096);
if (result.ok()) {
    // result.allocation.offset      : 相对 CMB 起点
    // result.allocation.bar_offset  : BAR 内偏移，包含 CMBLOC.OFST
    // result.allocation.host_address: CMBMSC.CBA + offset
    cmb.release(result.allocation.lease);
} else if (result.host_fallback) {
    // 不允许使用 CMB，改分配主机内存。
}
```

关键行为：

- `CMBMSC.CRE` 与 `CMBMSC.CMSE` 必须同时为 1；否则任何分配都优先返回
  `CmbError::Disabled`，即使其它能力字段也不合法。
- 五类用途分别受 `CMBSZ.SQS/CQS/LISTS/RDS/WDS` 门控。例如 `RDS=0, WDS=1`
  时写数据可分配，读数据返回 `PermissionDenied` 且 `host_fallback=true`。
- 分配采用地址升序 first-fit。起始地址强制至少 4 KiB 对齐；调用方请求更大
  的 2 的幂对齐时取两者较大值。
- 所有加法、对齐和 `SZ * SZU` 运算都先检查 64 位无符号溢出。
- 分配区间相对于 CMB 起点，因此不会落入 `CMBLOC.OFST` 之前的保留区；
  输出 `bar_offset` 时再加上该保留偏移。
- 释放使用 `CmbLease{id, token}`，重复释放、伪造 token 均返回
  `InvalidLease`；相邻空闲区自动合并。

### CMBLOC / CMBSZ 布局

| 寄存器 | 字段 | 位置 |
| --- | --- | --- |
| `CMBLOC` | `BIR` | bits 2:0 |
| `CMBLOC` | `CQMMS`, `CQPDS`, `CDPMLS`, `CDPCILS`, `CDMMMS`, `CQDA` | bits 3..8 |
| `CMBLOC` | `OFST`，4 KiB 单位 | bits 31:12 |
| `CMBSZ` | `SQS`, `CQS`, `LISTS`, `RDS`, `WDS` | bits 0..4 |
| `CMBSZ` | reserved | bits 7:5 |
| `CMBSZ` | `SZU` | bits 11:8 |
| `CMBSZ` | `SZ` | bits 31:12 |
| `CMBMSC` | `CRE`, `CMSE` | bits 0, 1 |
| `CMBMSC` | `CBA`，4 KiB 对齐 | bits 63:12 |

`SZU=0..6` 分别表示 4 KiB、64 KiB、1 MiB、16 MiB、256 MiB、4 GiB、64 GiB；
`SZU=7` 非法。

队列和列表的混用限制通过布局校验接口显式检查：

```cpp
cmb.validate_queue_layout(nvme::CMB_SQ, true, false);
// false: CmbError::MixedMemoryUnsupported

cmb.validate_list_layout(true, true, false);
// 依次检查 CDPMLS、CDPCILS、CDMMMS
```

## PMR 状态机

```text
DISABLED --begin_enable--> ENABLING --complete_enable--> ENABLED
ENABLED  --begin_disable--> DISABLING --complete_disable--> DISABLED
```

- `begin_disable()` 在仍有在途写句柄时返回 `Busy`，不会切出 `ENABLED`。
- 进入 `DISABLING` 后拒绝新分配，但已有读句柄仍可释放并完成。
- `complete_disable()` 要求所有读写句柄都已释放；这是对写栅栏的额外安全约束。
- 每次成功使能递增 generation。`barrier(generation)` 只在没有该代或更早代的
  写句柄时返回 `Complete`。
- `begin_write_barrier()` 会阻止新写分配；`poll_write_barrier()` 检查在途写，
  全部显式释放后 `end_write_barrier()` 才能解除栅栏。
- `PMREBS` 描述的是弹性缓冲，不一定是完整 PMR 容量。`PmrConfig::region_bytes`
  非零时作为 PMR 容量；为零时才回退到 `PMREBS` 解码值。

### HSTS 降级

| `PMRSTS.HSTS` | 新写 | 新读 | 已有读句柄 |
| --- | --- | --- | --- |
| `Normal` | 允许 | 允许 | 可完成 |
| `ReadOnly` | 拒绝，`HealthReadOnly` | 允许 | 可完成 |
| `RestoreError` / `Unreliable` | 拒绝，`HealthUnavailable` | 拒绝 | 可完成并释放 |
| reserved | 拒绝，`HealthUnavailable` | 拒绝 | 可完成并释放 |

`NRDY` 返回 `NotReady`；`CBAI` 返回 `ControllerBaseAddressInvalid`。所有故障
状态都不会强制回收句柄，调用方必须显式 `release()`。

## PMR 使用

```cpp
nvme::PmrConfig cfg;
cfg.capabilities = nvme::PmrCap::decode(pmrcap_raw);
cfg.elasticity_buffer = nvme::PmrEbs::decode(pmrebs_raw);
cfg.status = nvme::PmrSts::decode(pmrsts_raw);
cfg.region_bytes = pmr_capacity;

nvme::PmrRegion pmr(cfg);
pmr.begin_enable();
pmr.complete_enable();  // 进入 ENABLED，generation = 1

auto wr = pmr.acquire(nvme::PmrAccess::Write, 4096, 4096);
pmr.release(wr.lease);
```

## 测试覆盖

- `CMBLOC`/`CMBSZ`/`CMBMSC` 的字段边界、保留位和全部 `SZU` 编码。
- `PMRCAP`/`PMRCTL`/`PMRSTS`/`PMREBS` 的位域边界和非法编码。
- `CRE`/`CMSE` 双使能优先级，以及 `RDS=0, WDS=1` 的非对称权限。
- 最大 `SZ * SZU`、超大请求、主机基址加法溢出，确保不发生回绕。
- 页对齐、更大 2 的幂对齐、碎片化拒绝、按序释放后的空闲区合并。
- 队列混址、物理不连续、列表混址和独立位置能力门控。
- PMR 四态迁移、只读/不可用/未就绪/基址无效降级、写句柄栅栏和代际屏障。

## 集成约束

- 本库不执行 MMIO、DMA、加锁或阻塞等待；状态由调用方串行驱动。
- `std::vector`/`std::map` 仅用于保存空闲区和租约元数据，不包含外部依赖。
- 公共头文件不产生全局对象，可直接被多个翻译单元包含。
