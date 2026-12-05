实时车规虚拟化监视器在调度 ARM Cortex-R52/R82 处理器上的多个安全关键分区时，需在软件层精确复现两级 PMSAv8-R 内存保护单元的访存裁决逻辑，拦截客体分区配置重叠区域或突破 Hypervisor 边界的越权访问。请为该 C++17 监控宿主实现可嵌入的 EL2/EL1 两级 MPU 隔离引擎。

数据结构严格建模两级寄存器组：Stage-1（EL1 受管区）由 `PRBAR[i]` 与 `PRLAR[i]` 构成，Stage-2（EL2 监管区）由 `HPRBAR[j]` 与 `HPRLAR[j]` 构成。基址 `BASE` 与上界 `LIMIT` 均按 64 字节粒度对齐（低 6 位保留为属性与使能位），有效区间为闭区间 `[BASE & ~0x3F, (LIMIT | 0x3F)]`；条目含 `EN`（使能）、`XN`（不可执行）、`AP`（2 位访问权限：特权读写/全读写/特权只读/全只读）、`SH`（共享域）与 `AttrIndx`（索引 `MAIR0/MAIR1` 或 `HMAIR0/HMAIR1` 内存属性槽）。同时维护 `SCTLR.M`、`SCTLR.BR`、`HSCTLR.M`、`HSCTLR.BR` 与 `HCR.VM` 等控制位。

裁决与隔离规则：1）区间合法性：若使能条目的 `BASE > (LIMIT | 0x3F)` 视为无效区间不命中；2）重叠故障（Alignment/Region Overlap）：同一级 MPU 中若单次访存地址同时落入两个及以上 `EN=1` 的区域，按 PMSAv8-R 规范触发不可预测/区域重叠安全拒绝，禁止按索引优先级静默放行；3）背景区（Background Region）语义：仅当无使能区域命中且对应 `BR=1`、当前处于特权级时才回退至默认背景映射，非特权访问无命中一律触发 `PermissionFault`；4）两级权限交集：当 `HCR.VM=1` 时，Stage-1 与 Stage-2 必须先后独立通过，最终读写执行权限取两级最严格交集（任一级 `XN=1` 即禁止取指，任一级只读即禁止写入），内存类型按强序优先规则合成（Device 优先于 Normal Non-Cacheable，再优先于 Cacheable）。跨 64 字节边界的宽字访问需检验起止地址所在全部颗粒。

实现须纯 C++17 标准库完成，支持 macOS 下无告警编译，配套自包含测试集验证两级权限收窄、多区重叠阻断、背景区特权边界、跨边界宽访存及地址空间顶端 `0xFFFFFFFF` 边界无溢出。
