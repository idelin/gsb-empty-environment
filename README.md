主板固件初始化 SPI 闪存控制器时，依靠 Intel Flash Descriptor（IFD）的区域表、主控权限矩阵和保护区间寄存器（`PR0`–`PR4`）隔离 BIOS、ME、GbE 与描述符区域。请用 C++17 标准库构建可嵌入固件安全核查层与芯片组仿真器的 SPI 闪存访问隔离库，供总线控制器模型调用。

库须解析小端序 4KB Flash Descriptor 原始镜像：识别 `0x0FF0A55A` 签名、`FLMAP0`–`FLMAP2` 基址指针、`FLREG0`–`FLREG8`（按 4KB 粒度展开基址与限址）、主控权限寄存器 `FLMSTR1`–`FLMSTR5`，以及芯片组侧 `HSFS.FLOCKDN`、`BIOS_CNTL`（`BIOSWE`/`BLE`/`SMM_BWP`）和 `PR0`–`PR4` 保护区间。

关键安全语义：
1. 区域解码与别名检测：`Base > Limit` 视为未启用；对所有启用区域检测非预期物理区间重叠，防止主控借低权限区间别名覆写描述符或 ME 区。
2. 叠加访问裁决：任意主控发起读、写或擦除请求时，校验 `[addr, addr + len)` 防回绕且不跨越未授权区域，再叠加 `PR0`–`PR4` 的 `RPE`/`WPE` 拦截与 `BIOS_CNTL` 的写使能/SMM 保护约束。
3. 锁位不可逆状态机：`HSFS.FLOCKDN` 与 `BIOS_CNTL.BLE` 一旦置位，后续修改 `PR0`–`PR4`、关闭 `SMM_BWP` 或清除锁位均须静默阻断并记录违例，仅冷复位接口可重置。

交付 C++17 源码、构建配置与单元测试，验证正常多主控读写、跨区边界拦截、重叠 `FLREG` 拒绝、`PR` 写阻断及 `FLOCKDN` 锁定后篡改防护。
