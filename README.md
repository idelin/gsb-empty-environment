# VT-d Scalable-Mode DMA Isolation Verifier

零第三方依赖的 C++17 静态核验库，用于机密虚拟化控制面在分配 PCIe 设备前
检查 Intel VT-d Scalable Mode（Rev 4.1）转发表是否满足 DMA 物理隔离策略。

库只暴露 `include/vtd_static_verify.hpp` 与 `libvtd_static_verify`，不包含
命令行工具。所有结构均按内存中的小端序字节解析，不依赖宿主机端序。

## 能力

- 解析并校验 128-bit Root Entry、256-bit Context Entry、64-bit PASID
  Directory Entry 和 512-bit PASID Table Entry。
- 严格检查保留位、4KB 页表基址对齐和配置 MGAW，返回带结构名、位号、
  入口地址、GPA/HPA 与错误码的结构化诊断。
- 支持 AW=010b 的 4 级 48-bit 与 AW=011b 的 5 级 57-bit 遍历。
- 支持 PGTT=010b Second-Level 与 PGTT=011b Nested 翻译。
- Nested 模式下通过 SLPT 翻译 FLPTPTR、每一级 FLPT 表页和最终 GPA，
  并检查 FLPT 表页的 SLPT 读权限；启用 A/D 更新时还要求写权限。
- 最终 DMA 读/写权限按 FLPT 叶项与 SLPT 叶项求交集。
- 支持 SLPT 4KB、2MB、1GB 页，检查大页基址对齐及跨归属区间溢出。
- 检测 SLPT/FLPT 页表环路、PASID 越界、无效 AW/PGTT 和遍历资源上限。
- 对指定 BDF+PASID 全量遍历可达 SLPT/FLPT 叶项，并根据 HPA 归属表检出：
  PGTT=100b 直通、SLPT 指向 Hypervisor/他 VM、超大页跨 VM 溢出和不同
  安全域复用同一 DID。

## 关键策略

- `allow_pass_through=false` 时，PGTT=100b 直接返回
  `pass_through_bypass` 错误。静态门禁无法枚举直通地址空间，因此默认拒绝。
- `allow_mmio=false` 时，DMA 目标映射不能落在 MMIO 区间。按需显式开启。
- `target_vm_id` 必须与 `HpaKind::TargetVm` 区域中的 VM ID 一致。
- 未覆盖的 HPA、`OtherVm`、`Hypervisor` 均按 fail-closed 处理。
- `max_table_nodes` 防止恶意或损坏页表造成无界遍历；超限返回
  `traversal_limit_exceeded`，不会静默放行。

## 主要接口

```cpp
namespace vtd {

DecodeResult<RootEntry> parse_root_entry(
    const std::uint8_t*, std::size_t, const DecodeConfig& = {});
DecodeResult<ContextEntry> parse_context_entry(...);
DecodeResult<PasidDirectoryEntry> parse_pasid_directory_entry(...);
DecodeResult<PasidTableEntry> parse_pasid_table_entry(...);

class MemoryReader {
public:
    virtual bool read(std::uint64_t hpa, void*, std::size_t) const = 0;
};

class HpaOwnershipMap {
public:
    bool add_region(const HpaRegion&);
    HpaKind kind_at(std::uint64_t hpa, std::uint64_t* vm_id = nullptr) const;
    bool range_is_pure(std::uint64_t base, std::uint64_t size,
                       HpaKind kind, std::uint64_t vm_id) const;
};

VerificationResult verify_device(
    const MemoryReader&, const HpaOwnershipMap&, const VerificationConfig&,
    std::uint16_t bdf, std::uint32_t pasid, std::uint32_t security_domain,
    const std::vector<DeviceBinding>& peer_devices = {});

}
```

`VerificationConfig::root_table_hpa` 指向 4KB 对齐的 Scalable-Mode Root
Table。`verify_device` 用 BDF 的 bus 位选择 Root Entry、用 device/function
索引选择 Context Entry。`peer_devices` 用于解析其他设备的安全域和 DID，
发现跨域 DID 复用时返回 `did_domain_conflict`。

`VerificationResult::mappings` 包含成功枚举的最终 DMA 映射。即使目标映射
违规，也会保留映射事实并追加错误，便于控制面审计。

## 字段约定

实现遵循 Rev 4.1 的实际 DW 偏移：

- Root Entry：P=bit0，CTP/UCTP=bits63:12。
- Context Entry：P=bit0，DTE=bit2，PDTS=bits11:9，
  PASIDDIRPTR=bits63:12，RID_PASID=bits83:64。
- PASID Directory Entry：P=bit0，FPD=bit1，SMPTBLPTR=bits63:12。
- PASID Table Entry：P=bit0，AW=bits4:2，PGTT=bits8:6，
  DID=bits79:64，SLPTPTR 页地址=bits63:12，SRE=bit128，WPE=bit132，
  NXE=bit133，EAFE=bit134，FLPTPTR 页地址=bits191:140。
- SLPT/FLPT 叶项：R=bit0，W=bit1，PS=bit7，地址=bits51:12。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

构建对 Clang/GCC 强制启用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

自包含测试覆盖合法 4/5 级 Nested 翻译、权限收敛、A/D 写权限要求、
1GB/2MB 大页跨邻接 VM、PGTT 直通策略、保留位篡改、SLPT 指向 Hypervisor、
跨 VM 物理页泄漏、PASID 越界、页表环路和 DID 跨域冲突。
