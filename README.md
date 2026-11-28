# AMD-Vi Static Guard

一个可嵌入的 C++17、零第三方依赖静态库，用于在启用 AMD-Vi（IOMMU）直通设备前，
对内存中的 Device Table、I/O Page Table、Interrupt Remapping Table 和 IVMD
声明进行静态安全审计。库只读取调用方提供的物理内存，不访问 `/dev/mem`，也不执行
任何硬件 MMIO 操作。

## 交付内容

- `include/amdvi_guard/amdvi_guard.hpp`：公共接口、位字段视图、配置和审计报告。
- `src/amdvi_guard.cpp`：DTE、I/O 页表、128 位 IRTE、别名和 IVMD 校验实现。
- `tests/amdvi_guard_tests.cpp`：无第三方测试框架的攻防单元测试。
- `CMakeLists.txt`：静态库、安装规则和 CTest 集成。

## 构建与测试

```sh
cmake -S . -B "${TMPDIR}/amdvi-guard-build" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=clang++
cmake --build "${TMPDIR}/amdvi-guard-build" --parallel
ctest --test-dir "${TMPDIR}/amdvi-guard-build" --output-on-failure
```

库和测试目标均使用以下告警策略编译：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

安装后可直接链接 `libamdvi_guard.a`：

```sh
cmake --install "${TMPDIR}/amdvi-guard-build" --prefix /opt/amdvi-guard
```

## 嵌入示例

```cpp
#include "amdvi_guard/amdvi_guard.hpp"

amdvi_guard::ValidationConfig config;
config.device_table_base = 0x100000;
config.host_physical_address_width = 52;
config.guest_physical_address_width = 52;
config.allowed_apic_ids = {0, 1, 2, 3};

amdvi_guard::DeviceSpec device;
device.device_id = 0x0100;
device.tenant_id = 7;
device.interrupt_queue = 7;
device.target_apic_ids = {2, 3};
config.devices.push_back(device);

amdvi_guard::ProtectedRange hypervisor;
hypervisor.name = "hypervisor-private";
hypervisor.base = 0x40000000;
hypervisor.length = 0x20000000;
hypervisor.kind = amdvi_guard::ProtectedRangeKind::HypervisorProtected;
config.protected_ranges.push_back(hypervisor);

const amdvi_guard::ValidationReport report = amdvi_guard::validate(
    config,
    [](std::uint64_t physical_address, void* destination,
       std::size_t length) {
        // 从宿主机受信任的物理内存映射读取，返回 false 表示读取失败。
        return trusted_phys_read(physical_address, destination, length);
    });

if (!report.ok()) {
    const amdvi_guard::Issue* issue = report.first_error();
    // issue->code、issue->device_id、issue->address、issue->detail
}
```

也可以实现 `amdvi_guard::PhysicalMemory` 虚接口后调用另一个 `validate`
重载，避免 `std::function` 的类型擦除开销。

## 审计流程

1. 按 `device_table_base + DeviceID * 32` 读取 32 字节 DTE；配置了 IVHD
   Alias 范围时，按别名目标 DeviceID 解析同一 DTE。
2. 解析并校验 DTE 的 `V/TV/Mode/IR/IW/DomainID/根指针/中断重映射字段`
   和全部保留位。默认拒绝 `Mode=0` 直通。
3. 沿 DTE `Mode` 指定的 1–6 级页表遍历全部有效项，合并相邻映射，检查每级
   `IR/IW` 交集、SPA 地址宽度、页表保留位、页大小编码和保护区间重叠。
4. 按 `2^IntTabLen` 读取 DTE 指向的 128 位 IRTE 表，校验 `RemapEn`、APIC ID
   白名单、向量范围、Delivery Mode、目标模式和保留位。
5. 审计 IVMD：4KB 对齐、64 位回绕、宿主机保护区和逐设备严格等值映射。
6. 跨设备检查：不同租户共享 DTE、共享 DomainID、共享 IRTE 表，以及目标
   队列互斥的多设备共享 IRTE 表。

## 关键位布局与编码

### DTE（4 × 64 位）

| 字段 | 位置 |
| --- | --- |
| `V` | DW0 bit 0 |
| `TV` | DW0 bit 1 |
| `HAD` | DW0 bits 8:7 |
| `Mode` | DW0 bits 11:9 |
| Page Table Root | DW0 bits 51:12 |
| `PPR/GPRP/GIOV/GV/GLX` | DW0 bits 57:52（保留原值，不用于隔离） |
| `IR` / `IW` | DW0 bit 61 / bit 62 |
| `DomainID` | DW1 bits 15:0 |
| `IV` | DW2 bit 0 |
| `IntTabLen` | DW2 bits 4:1 |
| IRT Base | DW2 bits 51:6，128 字节对齐 |
| `IntCtl` | DW2 bits 61:60，要求 128 位 IRTE 模式值 2 |

DW0 其余位、DW1 高位、DW2 其余位和 DW3 必须为零。当前审计目标是宿主
非嵌套模式，因此不接受 GCR3/PASID 等 guest 扩展字段。

### I/O PTE（64 位）

| 字段 | 位置 |
| --- | --- |
| Present | bit 0 |
| Next Level | bits 11:9 |
| Page Address | bits 51:12 |
| `U` / `FC` | bit 59 / bit 60 |
| `IR` / `IW` | bit 61 / bit 62 |

`Next Level=0` 仅作为第 1 级 4KB 叶页接受；`Next Level=7` 为
大页/连续页。大页大小严格按规范低位全 1 编码计算：

```text
first_zero = count_trailing_ones(pte | 0xFFF)
page_size  = 1ULL << (first_zero + 1)
page_base  = (pte & 0x000FFFFFFFFFF000) & ~(page_size - 1)
```

同时校验页大小不小于当前页表项跨度、不大于 DTE `Mode` 可寻址范围，并对
大页覆盖的完整 SPA 区间做保护区检查。该规则可捕获非标准 2^n 大页越界。

### 128 位 IRTE

| 字段 | 位置 |
| --- | --- |
| `RemapEn` | DW0 bit 0 |
| FPD / RqEoi | DW0 bit 1 / bit 5 |
| Delivery Mode | DW0 bits 4:2 |
| Destination Mode | DW0 bit 6（仅接受物理模式） |
| Guest Mode | DW0 bit 7（拒绝） |
| Destination APIC ID | DW0 bits 31:8 + DW1 bits 63:56 |
| Vector | DW1 bits 7:0 |

只接受 Fixed（0）和 Lowest Priority（1）Delivery Mode。SMI、NMI、INIT、
ExtINT 和保留模式均拒绝。IRTE 保留位必须为零，`RemapEn=0` 的未使用项在
保留位检查后跳过。

## 安全策略

- 默认 `allow_identity_mode=false`，DTE `Mode=0` 直接判为不安全。
- APIC ID 白名单为空时 fail-closed；合法部署必须显式配置。
- 逻辑 APIC 目标模式拒绝，避免绕过物理 APIC ID 白名单。
- 同一 IRTE 表基址被不同租户共享，或目标 APIC/队列互斥的多个设备共享
  同一表，均判为错误。
- 同一 DTE 或同一 DomainID 被不同租户使用，均判为跨租户冲突。
- 页表遍历受 `max_page_table_reads` 和 `max_pte_visits` 预算保护，避免
  恶意页表导致无限或指数级遍历。
- 所有区间运算采用溢出检查；IVMD 和映射不得跨越 64 位地址回绕。

## 测试覆盖

`amdvi_guard_tests` 包含以下场景：

- 合法 4 级 I/O 页表和严格等值 IVMD。
- 合法 `Next Level=7` 2MB 大页及页大小解码。
- DTE `Mode=0` 透传绕过拒绝。
- 1GB 非标准大页跨越 Hypervisor 保护区间。
- IVHD Alias 范围导致不同租户共享 DTE。
- IRTE 伪造 NMI 注入。
- IVMD 64 位回绕。
- IRTE APIC 白名单和保留位。
- 多设备共享 IRTE 表且目标队列互斥。
- IVMD 声明区间与页表非等值映射。
- DTE 保留位非零拒绝。

## 边界说明

- 本库做的是静态快照审计，不替代硬件锁表。审计后固件或特权软件仍修改
  表项时需要重新审计或依赖 IOMMU 表锁/隔离机制。
- 当前支持 128 位 IRTE；32 位 legacy IRTE 会被 `IntCtl` 校验拒绝。
- 不支持 PASID、ATS 语义、guest GCR3 或嵌套 stage-2 审计；这些字段按
  严格保留位策略处理。
- 物理内存回调必须由调用方保证一致性和可信性。恶意回调可以提供虚假快照，
  因此回调本身必须位于 TCB 内。
