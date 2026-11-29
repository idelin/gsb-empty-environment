# VMX EPT Guard

`vmx::ept` 是一个零第三方依赖、仅头文件形式的 C++17 EPT 门禁库。它在装载 EPTP 前完成 EPTP/EPT 条目严格解码、EPT-Misconfiguration 检查、4/5 级完整页表遍历、有效权限合成，以及多 VM 的宿主机物理页归属和隔离分析。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
```

库接口通过 `#include "ept_guard.hpp"` 或 `#include "vmx/ept_guard.hpp"` 引入。CMake 接口目标为 `vmx::ept_guard`，并默认启用 `-Wall -Wextra -Wconversion -Werror`。

## 单 VM 核验

```cpp
#include "ept_guard.hpp"

vmx::ept::HardwareProfile hardware;
hardware.max_phy_addr = 52;
hardware.execute_only_supported = true;
hardware.mbec_enabled = true;

vmx::ept::EptValidator validator(hardware);
auto result = validator.validate(eptp_raw, [](std::uint64_t hpa, std::uint64_t& value) {
    return read_guest_physical_u64(hpa, value);
}, vm_id);

if (!result.report.ok()) {
    for (const auto& violation : result.report.violations()) {
        consume(vmx::ept::to_string(violation.code), violation.gpa, violation.hpa);
    }
}
```

`validate()` 会返回 `EptWalkResult`，其中 `mappings` 是全部 leaf 的 GPA→HPA 区间及按位与合成后的有效权限，`report` 汇总所有违规。若只需要快速失败，可提供返回 `false` 的 `MappingVisitor`。

## 多 VM 隔离

先用 `HpaOwnership` 登记宿主机物理页归属：

```cpp
vmx::ept::HpaOwnership ownership;
ownership.add_private_ram(vm1, 0x10000000, 0x40000000);
ownership.add_private_ram(vm2, 0x50000000, 0x40000000);
ownership.add_shared_readonly(vm2, 0x10001000, 0x1000);
ownership.add_hypervisor_sensitive(0x80000000, 0x10000);
ownership.add_vmcs(vm1, 0x81000000, 0x1000);
ownership.add_mmio(vm1, 0xF0000000, 0x1000);
```

然后提交 EPTP 集合：

```cpp
std::vector<vmx::ept::VmEpt> vms = {
    {vm1, eptp_raw_vm1, reader_vm1},
    {vm2, eptp_raw_vm2, reader_vm2},
};

vmx::ept::MultiVmValidator multi(hardware);
auto result = multi.validate(vms, ownership);
if (!result.report.ok()) {
    reject_eptp_load();
}
```

多 VM 阶段会检查：

- 非本 VM 私有 RAM、未授权共享页以及 MMIO 归属不匹配；
- 任意指向 Hypervisor/VMCS 敏感页的映射；
- 只读共享页被任何 VM 以可写权限映射；
- 不同 VM 在同一 HPA 上的可写别名；
- 1GB/2MB 大页跨越 HPA 归属边界、吞并相邻 VM 物理页；
- 单 VM 遍历阶段发现的父级 W/X 剥夺后被子级恢复的条目。

默认 `ValidationPolicy::enforce_wx = true`，要求最终有效权限满足 W XOR X；默认 `require_known_hpa = true`，多 VM 核验要求每个映射 HPA 均在归属表中。
