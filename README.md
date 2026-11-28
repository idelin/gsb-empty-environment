多租户 ARM64 云宿主机 Hypervisor 在启用 MPAM（Memory System Resource Partitioning and Monitoring，防末级缓存与内存带宽侧信道干扰）与 SPE（Statistical Profiling Extension，硬件采样剖析）时，需要静态核验每个 vCPU 的 EL2 虚拟化控制与映射寄存器快照，防止恶意客户机利用未拦截的 `MPAM1_EL1` 伪造他人租户的物理 `PARTID`/`PMG` 实施跨租户 LLC 缓存侧信道攻击，或借未受限的 SPE 采样缓冲区（`PMBPTR_EL1`/`PMBLIMITR_EL1`）越权覆盖宿主机/其他 VM 内存并泄漏 EL2 剖析样本。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **MPAM EL2 虚拟化映射（`MPAM2_EL2`/`MPAMHCR_EL2`/`MPAMVPMV_EL2`/`MPAMVPM0..7_EL2`）隔离核验**：按 ARM MPAM 架构规范解析宿主机 `MPAMIDR_EL1`（硬件最大 `PARTID_MAX`/`PMG_MAX`/`HAS_HCR`）以及每个 VM 的虚拟映射表（`MPAMVPMV_EL2` 32 位有效位图与 8 个 64 位 `MPAMVPMn_EL2` 寄存器，每个承载 4 个 16 位物理 `PhyPARTID`）；严格校验：(a) `MPAMHCR_EL2.EL0_VPMEN` 与 `EL1_VPMEN` 必须同时置 1（启用虚拟到物理 PARTID 重映射，严禁客户机直接使用物理 PARTID），且 `TRAP_MPAMIDR_EL1` 按策略拦截；(b) 所有有效虚拟映射槽位指向的物理 `PhyPARTID` 必须 `<= PARTID_MAX`、严禁映射到宿主机保留 `PARTID 0`、且不同互斥租户 VM 的物理 `PhyPARTID` 集合严格不相交（杜绝跨租户共享缓存分区实施 Prime+Probe 侧信道）；(c) 校验客户机 `MPAM1_EL1` 的 `PARTID_I`/`PARTID_D` 均落于有效 `MPAMVPMV_EL2` 位图内。
2. **SPE（`MDCR_EL2`/`PMSCR_EL1`/`PMBLIMITR_EL1`/`PMBPTR_EL1`）防 EL2 采样泄漏与缓冲越界核验**：解析 `MDCR_EL2` 的 `E2PB`（Owning Exception Level & Stage-2 翻译控制）与 `TPMS`（陷入 EL2 标志）、`PMSCR_EL1`（`E0SPE`/`E1SPE`/`PA`/`TS`）与 `PMBLIMITR_EL1`（`E` 使能位、`LIMIT` 4KB 对齐上限）、`PMBPTR_EL1`（当前写指针）；强制校验：(a) 若策略禁止客户机使用 SPE，必须置位 `MDCR_EL2.TPMS=1` 且 `E2PB=0b00`；(b) 若允许客户机使用 SPE，必须确保 `E2PB` 使用客户机自身的 Stage-1+Stage-2 翻译（拒绝 `E2PB=0b00/0b01` 将缓冲留在 EL2 地址空间导致客户机写入宿主物理内存）、`PMBPTR_EL1 < LIMIT` 且整个 `[PMBPTR_EL1, LIMIT)` 经客户机 Stage-2 映射表验证全部落在其授权可写 IPA 区间内（严禁覆盖保护区）；(c) 禁止开启未授权的 `PMSCR_EL1.PA=1` 物理地址泄漏位，且在跨 VM 切换轨迹中核验切出前必须完成 `PSB CSYNC` 排空与 `PMBLIMITR_EL1.E=0` 关闭，防止采样记录延迟落入下一个 VM 的内存缓冲。

交付头文件、源码、构建配置与单元测试，覆盖合法多租户 MPAM 虚拟映射与 SPE 隔离、跨租户复用同一 `PhyPARTID` 侧信道违例、`EL1_VPMEN=0` 直通物理 PARTID 拦截、SPE `E2PB` 误配指向 EL2、采样缓冲越出授权区间以及跨 VM 切换漏关 `PMBLIMITR_EL1.E` 泄漏等场景。

---

## 实现说明（`hvsec` 静态库）

### 目录结构

- `include/hvsec/report.h` — 违规码 `Code`、严重级别与 `Report` 收集器
- `include/hvsec/mpam.h` / `src/mpam.cpp` — MPAM EL2 虚拟化映射隔离核验
- `include/hvsec/spe.h` / `src/spe.cpp` — SPE 防 EL2 采样泄漏与缓冲越界核验
- `tests/` — 零依赖单元测试（68 项检查）

### 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

库与测试均以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译，无任何第三方依赖。

### 接口概览

- MPAM：`hvsec::mpam::validate_vm(host, policy, vm, report)` 校验单 VM 快照；
  `hvsec::mpam::validate_isolation(host, policy, vms, report)` 额外强制互斥租户
  的物理 `PhyPARTID` 集合严格不相交。寄存器均提供 `from_raw(uint64_t)` 按 ARM ARM
  位域解析（`MPAMIDR_EL1`/`MPAMHCR_EL2`/`MPAM1_EL1`/`MPAMVPMV_EL2`/`MPAMVPM0..7_EL2`）。
- SPE：`hvsec::spe::validate_vm(policy, vm, report)` 按策略校验 `MDCR_EL2.E2PB/TPMS`、
  `PMSCR_EL1.PA`、`PMBPTR_EL1 < LIMIT` 及 `[PMBPTR_EL1, LIMIT)` 对授权可写 IPA 区间
  的完全覆盖；`hvsec::spe::validate_switch_out(event, report)` 核验跨 VM 切出前的
  `PSB CSYNC` 排空与 `PMBLIMITR_EL1.E=0`。
- 所有违例以 `hvsec::Finding{code, severity, vm_id, message}` 形式汇入
  `hvsec::Report`，`report.ok()` 表示无错误级违例。
