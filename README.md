物联网固件仿真宿主在模拟 Nordic nRF91/nRF54 系列 MCU 的 Armv8-M TrustZone 运行态时，需要准确裁决非安全固件试图越界访问安全外设寄存器或借由 EasyDMA 通道读写受保护存储区的行为。请为该 C++17 仿真宿主实现可嵌入的 SPU（System Protection Unit）硬件隔离仲裁库。

核心模型覆盖四类寄存器组与权限域：1）Flash 区域表（`FLASHREGION[n].PERM`），每槽管理固定 32KB 对齐块，含 `READ`、`WRITE`、`EXECUTE`、`SECATTR`（安全属性位）及一次性锁定 `LOCK` 位；2）RAM 区域表（`RAMREGION[n].PERM`），每槽管理固定 8KB 对齐块，具备同等读写执行、安全属性与锁定位；3）外设归属表（`PERIPHID[id].PERM`），以 8 位外设槽位标识，含 `SECATTR`、`DMASEC`（安全 DMA 使能）、`PRESENT`（硬件存在位）、`SECUREMAPPING`（固定安全/固定非安全/可编程/分域模式）与 `LOCK`；4）外部域配置（`EXTDOMAIN[k].PERM`）及端口引脚映射（`GPIOPORT[p].PERM`）。

安全不变量与防护约束：任何标记 `LOCK=1` 的区域或外设条目在硬复位前拒绝后续写改写，且对 `SECUREMAPPING` 为固定安全或固定非安全的外设不得修改 `SECATTR`；非安全 CPU 事务访问 `SECATTR=1` 的 Flash、RAM 或外设必须触发安全故障（`SecFault`）并记录违规源地址、事务类型与域号；开启 EasyDMA 的外设在执行总线搬运时，若外设自身处于非安全态或 `DMASEC=0`，其源地址与目的地址跨越的任何 8KB/32KB 块中只要存在 `SECATTR=1` 或缺少对应 `READ`/`WRITE` 权限即须整笔阻断，防止跨块边界的 DMA 越权读写；处于可编程外设分域模式时，仅允许外设按其当前归属域访问对应引脚集合。跨槽位非对齐访问（如横跨相邻两个 8KB RAM 块的 4 字节读写）必须拆分为各块独立校验且全部放行方可成功。

请以 C++17 标准库独立构建，不引入第三方库，在 macOS 下以 `-Wall -Wextra` 干净编译，并附带自包含单元测试，覆盖锁定位防改写、跨块非对齐访问拆分、EasyDMA 安全属性越界拦截、固定映射外设不可降级以及硬复位状态恢复。
