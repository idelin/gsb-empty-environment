Infineon Traveo II 与 PSoC 6 芯片借 PROT 子系统（`SMPU`/`PPU`）为总线主控分配 4 位保护上下文（`PC0–PC15`），并在每组保护结构内成对部署从属区（`SLAVE`）与主控区（`MASTER`）防策略自篡改。请用纯 C++17 标准库编写可嵌入固件安全层与总线模型的 PROT 隔离仲裁库，供互连路由器调用。

库须按小端序解析最多 16 组 `SMPU_STRUCT[i]` 与 `PPU_STRUCT[j]`：`ADDR0`/`ATT0`（从属基址、8 位 `SUBREGION_DISABLE`、5 位 `REGION_SIZE` 编码 `2^(size+1)` 字节、16 位 `PC_MASK`、`NS`、`UR`/`UW`/`UX`/`PR`/`PW`/`PX`、`PC_MATCH`、`ENABLED`）及保护该配置自身的 `ADDR1`/`ATT1`。

核心安全不变量：
1. 高编号覆盖与子区域穿透：多 `SMPU` 命中时取最高索引裁决；仅 `REGION_SIZE >= 256` 字节可启用 `SUBREGION_DISABLE`，落入屏蔽子区域的访问回落低编号区或默认拒绝。
2. `PC_MATCH` 与 `MASTER` 防篡改：`PC_MATCH=1` 仅作地址匹配并将权限校验后移；修改 `ADDR0`/`ATT0` 必须先经对应 `ADDR1`/`ATT1` 鉴权，阻断无权主控自提权。
3. 跨子区域突发原子性：突发 `[addr, addr + len)` 防 32/64 位回绕，跨子区域或 `SMPU` 边界逐段校验 `PC`/`NS`/特权位，任一字节越权原子拒绝并锁存首错。
4. `PC` 切换白名单与不可逆锁：主控仅可切换至 `MS_CTL.PC_MASK` 允许的 `PC`；锁定位或全局冻结置位后禁止再写，仅冷复位解除。

附 C++17 源码、构建脚本与单元测试，验证高编号优先、子区域穿透、`MASTER` 防篡改、`PC` 越界切换及跨界突发中止。
