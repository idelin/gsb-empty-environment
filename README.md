# ARM64 Stage-2 转换表核验库

面向 ARM64 Type-1 Hypervisor/VMM 的 C++17、零外部依赖、可嵌入核验库。输入为
`VTCR_EL2`、`VTTBR_EL2` 和原始小端物理页镜像，输出结构化诊断以及按 VMID
合并后的可达 IPA→PA 映射。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标为 `arm64_stage2_verifier`。公开头文件是
`include/arm64/stage2_verifier.hpp`。库、测试和公开头文件均按
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 构建。

## 使用

```cpp
#include "arm64/stage2_verifier.hpp"

#include <cstdint>
#include <vector>

arm64::stage2::PhysicalPageStore pages;
std::vector<std::uint8_t> root_page(4096, 0);
pages.add_page(0x8000'0000, root_page);

arm64::stage2::VmImage vm;
vm.name = "guest-1";
vm.vtcr = /* VTCR_EL2 */;
vm.vttbr = /* VTTBR_EL2 */;
vm.owned_pa.push_back({0x1'0000'0000ULL, 0x4000'0000ULL});

arm64::stage2::ValidationPolicy policy;
policy.host_reserved.push_back({0x4000'0000ULL, 0x1000'0000ULL});
policy.host_shared.push_back({0x5000'0000ULL, 0x1000'0000ULL});

const auto report =
    arm64::stage2::verify_stage2(vm, pages, policy);
if (!report.ok()) {
  for (const auto& diagnostic : report.diagnostics) {
    // diagnostic.code / level / IPA / PA / descriptor / message
  }
}
```

批量核验会检测活动 VMID 冲突、不同 VMID 的物理帧重叠，并生成
`mappings_by_vmid`：

```cpp
const auto batch =
    arm64::stage2::verify_stage2_batch({vm1, vm2}, pages, policy);
```

## 架构核验范围

- 严格解析 `VTCR_EL2` 的 `T0SZ`、`SL0`、`TG0`、`PS`、`VS`、`HA`、`HD`，
  拒绝保留位和保留字段编码。
- 支持 4KB、16KB、64KB 粒度；根据 IPA 宽度计算 1–16 个连续初始拼接页，
  并校验 `SL0` 与所需起始层级一致。
- 解析 `VTTBR_EL2.BADDR`/`VMID`/`CnP`；校验初始表大小对齐、PA 位宽和
  末页越界。`VS=0` 时高 8 位显式 VMID 被忽略，所有比较使用有效的 8 位
  VMID，因此可拦截高位不同的 VMID 别名。
- 遍历 2/3/4 级表，支持各级 Block（如 1GB、2MB、32MB、512MB）和
  Level 3 Page。检测表地址未对齐、非法层级、缺失/尺寸错误的页镜像、
  以及祖先节点成环。
- 校验 `S2AP`、`AF`、`XN[1:0]`。`XN` 按 ARMv8.2-TTS2UXN 的
  `bits[54:53]` 语义分别计算 EL0/EL1 可执行性；默认拒绝可写且可执行
  映射（W^X）。
- 对 `MemAttr[3:0]` 做 Device/Normal 分类；可通过
  `expected_device_pa`/`expected_normal_pa` 将物理区域与预期类型绑定，
  拦截 Device/Normal 混淆造成的缓存属性别名。
- 校验 `Contiguous[52]`：组必须从 16 项边界开始，16 个成员均为同一级
  叶项、属性一致、物理地址按块/页大小连续。
- 策略层可声明 EL2 宿主保留区、只读宿主共享区、其他租户区间和本 VM
  允许区间；Block 的完整输出范围会参与包含与重叠检查，而不只检查首地址。
- 输出按 IPA 排序、合并相邻同属性映射，并检测同 VM 的 IPA 重叠。

## 诊断语义

每条 `Diagnostic` 包含稳定枚举、severity、VMID、页表层级、表物理地址、
IPA、PA、原始描述符和可读消息。`VerificationReport::ok()` 仅在不存在
`Severity::error` 时返回 true。配置解析失败时仍返回已成功解析的部分，
但不会继续执行不可信的页表遍历。

`PhysicalPageStore` 按基地址精确匹配物理页。页镜像必须是小端格式，且
页表页大小必须与 `TG0` 粒度完全一致。叶项指向的普通物理帧无需出现在
镜像中。

## 测试覆盖

`tests/test_stage2_verifier.cpp` 覆盖：

- 4KB 两级拼接初始表、16KB 和 64KB 各 16 页拼接初始表；
- `BADDR` 初始表对齐错误、`SL0/T0SZ` 不一致、VTCR 保留位；
- 8 位 VMID 高位别名与批量 VMID 冲突；
- `Contiguous` 物理地址断裂和属性不一致；
- Block 低位未对齐、Block 跨越其他租户区间、Block 超出 `PS`；
- 页表自环、W^X、宿主共享区可写、Device/Normal 类型冲突。
