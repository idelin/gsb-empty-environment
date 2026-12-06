Analog Devices Blackfin（ADSP-BF5xx）处理器通过 16 项指令/数据缓存保护后备缓冲（ICPLB/DCPLB）与 LockBox 一次性可编程（OTP）安全模式，在实时 DSP 环境中隔离安全固件与非可信任务。请用纯 C++17 标准库实现可嵌入安全监控器的 CPLB 与 LockBox 隔离状态机，供访存与安全模式控制器调用。

状态机须维护 16 组 `DCPLB_ADDR`/`DCPLB_DATA` 与 `ICPLB_ADDR`/`ICPLB_DATA`（含 `CPLB_VALID`、`CPLB_LOCK`、四档 `PAGE_SIZE` 1KB/4KB/1MB/4MB、`CPLB_USER_RD`、`CPLB_USER_WR`、`CPLB_SUPV_WR`）、`DMEM_CONTROL`/`IMEM_CONTROL`，以及 LockBox `SECURE_STATUS`（开放态、认证中、安全执行态、永久锁止）与 `SECURE_SYSSWT` 屏蔽位。

核心安全不变量：
1. 自然对齐与多命中阻断：装入表项校验基址按页尺寸对齐且无 32 位回绕；单次访存命中两条及以上有效 CPLB 项立即触发 `CPLB_MULTIPLE_HITS` 异常，未命中拒绝默认放行。
2. `CPLB_LOCK` 防驱逐与读写分离：`CPLB_LOCK=1` 表项拒绝普通替换，仅特权安全态按重配序列修改；取指走 ICPLB、数据走 DCPLB，用户态写无 `CPLB_USER_WR` 或特权态写无 `CPLB_SUPV_WR` 均拦截。
3. LockBox 认证与 L1 隔离：进入安全态前经注入验签回调核验固件摘要并校验 OTP 单调版本号防回滚；安全态内关闭外部 JTAG/非安全 DMA 对受保护 L1 SRAM 的访问，退出时清零暂存区。
4. 失败阈值与永久锁止：连续认证失败达阈值或熔断锁止位烧录后不可逆转入锁止态，阻断后续安全入口。

附带 C++17 源码、构建配置与自动化测试，覆盖多档 CPLB、多命中异常、`CPLB_LOCK` 防驱逐、L1 DMA 阻断及 OTP 防回滚锁止。
