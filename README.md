# ARM64 VMSAv8-64 Double-Stage Audit

可嵌入的 C++17 静态库，用于在 ARM64 机密虚拟化 Hypervisor 接管工作负载前，
联合审计客户机 Stage-1（`TTBR1_EL1` / `TCR_EL1` / `SCTLR_EL1`）与宿主
Stage-2（`VTTBR_EL2` / `VTCR_EL2`）页表。库不依赖第三方组件，构建启用
`-std=c++17 -Wall -Wextra -Wconversion -Werror`。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

作为子目录嵌入：

```cmake
add_subdirectory(armv8-vmsa-audit)
target_link_libraries(your_hypervisor PRIVATE armv8::vmsa_audit)
```

公共接口位于 `include/armv8_vmsa_audit.hpp`，实现位于
`src/armv8_vmsa_audit.cpp`。物理内存回调每次提供 8 字节小端页表描述符。

## 检查范围

### 1. 控制寄存器与拼接根表

- 解析 `VTCR_EL2.T0SZ`、`SL0`、`TG0`、`PS`、`VS` 和
  `VTTBR_EL2.BADDR` / `VMID` / `CnP`。
- Stage-2 输入地址限定为 25–48 位（`T0SZ=16..39`），输出地址限定为
  32/36/40/42/44/48 位；不启用 LPA2 52 位扩展。
- `SL0` 按架构编码解码，而不是把原始值直接当作级号：

| Granule | `SL0=0` | `SL0=1` | `SL0=2` | `SL0=3` |
| --- | --- | --- | --- | --- |
| 4KB | L2 | L1 | L0 | reserved |
| 16KB / 64KB | L3 | L2 | L1 | reserved |

- 单级表覆盖位数为
  `index_bits + level_shift`。拼接根表数为
  `1 << max(0, input_bits - coverage_bits)`，必须位于 1–16。
- 根表总大小为 `concat_tables * page_size`。`VTTBR_EL2.BADDR`
  必须自然对齐该大小，且 `BADDR + root_size` 不超过 `PS`。
- 任何无法由所选 `(TG0, SL0, T0SZ)` 在 16 张表内覆盖的组合返回
  `INVALID_VTCR_COMBINATION`。

### 2. Stage-2 遍历与宿主隔离

- 从物理内存回调遍历 L0–L3，支持 Table、Block、Page 与 `Contiguous`
  描述符；块/页大小由粒度和级号精确计算，因此 2MB / 1GB 大页按完整
  区间检查。
- 校验描述符类型、级号、块对齐、保留位、输出地址与 `PS` 上限。
- Stage-2 字段按 `S2AP[1:0]=bits[7:6]`、`MemAttr[3:0]=bits[5:2]`、
  `XN[0]=bit[53]`、`XN[1]=bit[54]` 解码。
- `S2AP=0b00` 返回 `INVALID_S2AP`。`MemAttr=0b0000..0b0011` 归为
  Device，`0b0100..0b1111` 归为 Normal。
- Device 映射必须完整落入 `authorized_mmio_ranges`；Normal 映射不得
  覆盖 MMIO 区；可选的 `normal_ram_ranges` 与
  `enforce_normal_ram_containment` 可进一步限制 RAM 归属。
- 任何可达 PA 与 `protected_ranges` 相交即返回
  `PROTECTED_REGION_OVERLAP`，包括大页仅部分跨入保护区的情况。
- `allow_xs` 与 `allow_dbm` 可显式接受可选 `FnXS`/`DBM` 位；默认按
  ARMv8-A 基线将二者视为保留位。

### 3. 联合 W^X 与特权隔离

- 从 `TTBR1_EL1` / `TCR_EL1.TG1,T1SZ,IPS` 推导 Stage-1 起始级和根表范围
  （支持 25–48 位 TTBR1 输入地址），
  按 `SCTLR_EL1.WXN` 处理写权限隐含的 execute-never。
- 枚举 Stage-1 叶子映射与 Stage-2 叶子映射，按 IPA 交集切分，输出每个
  最终 `VA -> IPA -> PA` 区间的联合权限。
- Stage-1 `AP[2:1]=bits[7:6]`、`PXN=bit[53]`、`UXN=bit[54]`；
  表项级 `PXNTable` / `UXNTable` 会向子树传播。
- 联合权限同时满足任一可写与任一可执行时返回
  `COMBINED_WX_VIOLATION`。
- EL1 可执行且 EL0 可写时同时返回 `KERNEL_CODE_EL0_WRITABLE` 与
  `RET2USR_RISK`；`PXN=1`、`UXN=1`、Stage-2 `XN` 或 Stage-2 只读映射
  均可作为对应兜底。

### 4. 跨 VM 隔离

- `audit_vm_isolation()` 检查不同 VM 的 VMID 复用。
- 不同 VM 的可达 PA 相交且任一方可写时返回
  `SHARED_WRITABLE_PAGE`；双方均只读的共享代码页允许。

## 调用示例

```cpp
#include "armv8_vmsa_audit.hpp"

using namespace armv8::vmsa;

PhysicalRead read_entry = [](std::uint64_t pa, void* dst, std::size_t size) {
    // The callback must return one little-endian 64-bit translation entry.
    return read_host_physical(pa, dst, size);
};

Stage2Policy policy;
policy.protected_ranges.push_back({0x0000000080000000ULL, 0x0000000000100000ULL});
policy.authorized_mmio_ranges.push_back({0x0000000090000000ULL, 0x0000000000010000ULL});

const Stage2AuditResult stage2 =
    audit_stage2({vtcr_el2, vttbr_el2}, read_entry, policy);
const Stage1AuditResult stage1 =
    audit_stage1({ttbr1_el1, tcr_el1, sctlr_el1}, read_entry);
const JointAuditResult joint = audit_joint(stage1, stage2);

for (const AuditIssue& issue : stage1.layout.issues) {
    report(to_string(issue.code), issue.message);
}
for (const AuditIssue& issue : stage2.issues) {
    report(to_string(issue.code), issue.message);
}
for (const AuditIssue& issue : joint.issues) {
    report(to_string(issue.code), issue.message);
}
```

## 测试覆盖

`tests/test_armv8_vmsa_audit.cpp` 覆盖：

- 合法 4KB/40-bit IPA 双根表拼接与 16KB/40-bit IPA 的 16 根表拼接；
- 非法 `(TG0, SL0, T0SZ)`、保留 `SL0/TG0`、8-bit VMID 高位污染；
- `VTTBR_EL2` 对拼接根表大小对齐违例；
- 2MB 与 1GB Block 部分跨入 Hypervisor 保护区；
- `S2AP=0b00`、保留位、未授权 MMIO 与合法 MMIO allowlist；
- 联合 W+X、EL1 执行且 EL0 可写、缺失 PXN 的 ret2usr 风险；
- `SCTLR_EL1.WXN=1`、PXN/UXN 的缓解路径；
- 跨 VM 共享可写页、VMID 复用及只读共享代码页豁免。
