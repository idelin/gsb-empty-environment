国产指令集虚拟化测试框架在验证 LoongArch64 LVZ（Loongson Virtualization）扩展的安全隔离边界时，需要一套独立于物理芯片的软件裁决模型，用于检测客体虚拟机（Guest）特权指令逃逸、伪造虚拟中断或利用 GID 错配污染宿主 TLB。请为该 C++17 框架实现可导入的 LVZ 虚拟化安全状态机库。

寄存器与上下文状态涵盖：宿主侧控制寄存器 `GSTAT`（含 `PGM` 客体模式位、`GID` 8 位客体标识、`GIDBIT`）、`GCFG`（配置可直通特性与陷入掩码，如 `MATP` 内存访问类型控制、`TITP` 定时器陷入、`GPERF` 性能计数器、`GPM` 特权级控制）、`GINTC`（含 `HWIS` 硬件中断状态、`HWIP` 挂起位、`HWIC` 清除位）、`GTLBC`（含 `TGID` 目标客体号、`USETGID` 开关、`TOTI` 仅操作客体 TLB 标志）；客体侧受控 CSR 视图（当前模式寄存器 `PLV` 特权位与 `IE` 中断使能位、`ESTAT`、`TCFG`）以及带 `(GID, ASID, VPN, G_global, PLV, MAT)` 标签的 TLB 条目表。

核心安全不变量：1）特权与陷入裁决：当 `GSTAT.PGM=1` 时，客体执行敏感 CSR 读写或 `IOCSR`/`CACHE`/`INVTLB` 指令，必须先校验客体当前特权级 `PLV`（仅 PLV0 允许特权操作，PLV3 触发客体内部 `IPE`），再依据 `GCFG` 对应直通位决定是安全更新客体视图还是强制陷入宿主（`GSPR` 客体特权异常），禁止客体修改仅宿主可见的 `GSTAT`/`GCFG`/`GINTC`/`GTLBC`；2）TLB 跨客体隔离：客体模式下发起 `INVTLB` 刷新或地址查找时，硬件强制将操作范围限定在当前 `GSTAT.GID`，即使客体显式指定全局位 `G=1` 也不得命中或冲刷宿主（`GID=0`）或其他 `GID` 的映射表项；宿主侧仅在 `GTLBC.USETGID=1` 时按 `TGID` 精准维护对应客体 TLB；3）虚拟中断注入隔离：`GINTC` 注入的中断仅在 `GSTAT.PGM=1` 且客体全局中断使能 `IE=1` 时对当前 `GID` 可见，切出客体态时不得泄漏触发宿主中断；4）GID=0 保留约束：严禁将客体上下文的 `GID` 设为宿主保留值 0 或超出 `GIDBIT` 定义的有效位宽。

工程使用 C++17 标准库实现，无外部依赖，需在 macOS 下干净编译并通过单元测试，覆盖客体越权访问宿主 CSR 陷入、跨 GID 的 TLB 冲刷拦截、全局位隔离以及 `GINTC` 中断边界。
