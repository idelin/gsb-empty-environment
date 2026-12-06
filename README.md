工业实时以太网借助 openSAFETY（IEC 61784-3-12）在黑色通道之上通过双子帧结构、唯一设备标识（UDID）异或防错址与连续时间防重放抵御帧注入、重放与伪装攻击。请用纯 C++17 标准库编写可嵌入工业安全控制器通信栈的 openSAFETY 校验与 SNMT 状态机库，供安全协议收发层调用。

库须编解码双子帧报文：子帧 1 含 `ADR1`（10 位 `SADR`）、`ID1`（SNMT/SSDO/SPDO）、`LE`（0–254 字节）、16 位小端 `CT`、`DATA` 与 `CRC1`；子帧 2 含 `ADR2`（`ADR1` 与 10 位 `SDN` 及目标 `UDID` 按规范异或）、`ID2`、`CT2`、`DATA2` 及 `CRC2`。`LE <= 8` 用 CRC-8（`0x2F`），`LE > 8` 用 CRC-16（`0x5935` 或扩展 `0x755B`）。

核心安全不变量：
1. 双子帧一致性与 UDID/SDN 绑定：分别校验 `CRC1`/`CRC2`、核对双子帧 `LE`/`CT`/`DATA` 逐字节一致，并还原校验 `ADR2` 中的 `SDN` 与注册 `UDID` 匹配，阻断跨安全域窜包与局部篡改。
2. 16 位 CT 模回绕防重放：按 `(SADR, 方向)` 维护单调 `CT` 与前向窗，正确处理 `0xFFFF -> 0x0000` 回绕；重放旧 `CT`、超窗跳跃或 `SCT` 看门狗超时即丢弃并转入 `SAFE_STATE`。
3. SNMT 生命周期门禁：严格按 `INITIAL -> PRE_OPERATIONAL -> OPERATIONAL` 推进（依次核验 `UDID_Request`、`SADR_Assign`、参数哈希 `SN_Set_To_Op`）；未达 `OPERATIONAL` 或已入 `SAFE_STATE` 时拒收一切 SPDO，禁止未经复位回退。
4. 长度与保留码拦截：总帧长须与 `LE` 及 CRC 字节数精确吻合，拒绝尾随冗余与未定义 `ID`。

附带 C++17 源码、构建脚本与单元测试，验证短/长帧双 CRC、`SDN`/`UDID` 伪造阻断、`CT` 回绕重放拦截及 SNMT 状态机。
