机密虚拟机管理平台在审计宿主机安全状态时，需要对 AMD SEV-SNP 的反向映射表（RMP, Reverse Map Table）、页验证状态及虚拟特权级（VMPL 0–3）权限配置执行独立核验，防止恶意或故障 Hypervisor 通过双重页映射（Double Mapping / Aliasing）、跨 ASID 物理页重用、未验证页注入或 VMPL 提权破坏机密客户机内存完整性。请在当前仓库中实现可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **128 位 RMP Entry 原始二进制解析与物理页状态机核验**：解析每个 4KB 宿主物理页（SPA）对应的 16 字节 RMP 表项（`Assigned`、`PageSize` 4KB/2MB、`Immutable`、`ASID`、`GPA`、`Validated`、`VMSA` 及保留位）；对标记为 2MB 大页（`PageSize=1`）的 RMP 组，校验 512 个连续 4KB 子项的 2MB 对齐、主表项一致性与禁止部分子页被其他 ASID 抢占或切分后残留旧 `Validated=1` 状态。
2. **双重映射（GPA Aliasing）与跨 ASID 隔离冲突检测**：结合输入的多客户机 NPT（Nested Page Table）映射快照与 RMP 全表，验证每一条指向机密页（C-bit 置位）的 NPT 映射满足严格双射不变量：(a) 对应 SPA 的 RMP 项必须 `Assigned=1`、归属同一 `ASID` 且 `RMP.GPA == NPT.GPA`；(b) 同一 `(ASID, GPA)` 不得映射到两个不同 SPA，同一机密 SPA 也不得被两个不同 GPA 或不同 ASID 映射；(c) `Immutable=1` 的固件/元数据页禁止被任意客户机以可写或 VMSA 方式映射。
3. **VMPL 0–3 权限矩阵与 VMSA 劫持防御核验**：解析每个机密页的 4 组 8 位 VMPL 权限字节（Read、Write、UserExecute、SupervisorExecute、SSS 影子栈位）与客户机 VMSA（VM Save Area）页列表；强制校验：(a) `VMSA=1` 的页不得对任何 VMPL 开放写权限，且必须已通过 `Validated=1`；(b) 低特权级（如 VMPL 2/3）不得拥有修改高特权级（VMPL 0）代码页或 VMSA 页的写权限；(c) 校验 `RMPUPDATE` / `PVALIDATE` / `RMPADJUST` 状态跃迁日志序列，拒绝未经 `PVALIDATE` 清除就重分配给新 ASID 的页重放攻击，以及非 VMPL0 发起的权限提升。

请交付清晰的头文件 API、实现、构建配置与单元测试，覆盖 2MB RMP 分裂残留 Validated 漏洞、NPT 与 RMP GPA 失配的页面重映射攻击、跨 ASID 物理页窃取、VMSA 可写劫持、VMPL 越权提权及合法状态机跃迁等场景。
