虚拟化宿主机在启用 AMD-Vi（IOMMU）直通外设前，需要静态校验内存中的设备表（Device Table）、I/O 页表与中断重映射表（Interrupt Remapping Table），防止恶意固件或错误配置让 PCIe 设备通过 DMA 读写 Hypervisor 私有内存或伪造 MSI 中断注入宿主机内核。请在当前仓库中构建一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，且满足 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译），完成以下核验能力：

1. **256 位 Device Table Entry（DTE）按位解析与安全位校验**：按 AMD I/O Virtualization Technology 规范从物理内存回调读取并解析每个 DeviceID 对应的 32 字节 DTE，校验 `V`（Valid）、`TV`（Translation Valid）、`Mode`（0 为透传须按隔离策略拒绝，1–6 对应 1–6 级页表）、`IR`/`IW`（读/写权限）、`DomainID`、`Page Table Root Pointer` 4KB 对齐、`IntTabLen`/`IntCtl`（拒绝未启用中断重映射的直通设备）及保留位必须为零；若配置了 `IVHD` 别名范围（Alias Start/End），需检测不同安全域设备共享同一 DTE 导致的跨租户 DMA 越权。
2. **多级 AMD-Vi I/O 页表遍历与大页边界逃逸检测**：沿 `Mode` 指定的 1–6 级页表逐级解析 64 位页表项，支持 4KB 叶页及 `Next Level = 7` 编码的任意 2^n 大页（依据低位全 1 掩码计算页大小与基址对齐），校验保留位、权限位（IR/IW 沿路径取交集）与输出物理地址上限（不得超过 `Guest/Host Physical Address Width`）；对每个设备执行全地址区间遍历并合并有效映射，拦截任意落在 Hypervisor 保护区间或敏感 MMIO 区间内的映射（含非标准大页跨边界覆盖）。
3. **128 位 Interrupt Remapping Table Entry（IRTE）防伪造中断核验**：解析设备 DTE 指向的 Interrupt Table（2^IntTabLen 条 128 位 IRTE），校验 `RemapEn`、目标 APIC ID 白名单、向量号（Vector）范围、Delivery Mode（拒绝直通设备注入 NMI/SMI/INIT/ExtINT 等特权中断）及保留位；拒绝多设备共享同一 IRTE 表基址且目标队列互斥的配置。
4. **Unity-Mapped（IVMD）区间一致性审计**：校验固件声明的 IVMD（I/O Virtualization Memory Definition）区间对齐与防 64 位回绕，确认 IVMD 未与宿主机内核保护区重叠且已在对应设备页表中建立严格等值映射。

提供完整头文件、实现、构建脚本与单元测试，覆盖合法多级/大页映射、DTE Mode=0 透传绕过、非标准 2^n 大页越界覆盖保护区、别名范围跨租户冲突、IRTE 伪造 NMI 注入及 IVMD 64 位回绕等攻防用例。
