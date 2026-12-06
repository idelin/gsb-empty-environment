Sony FeliCa（JIS X 6319-4）非接触智能卡借两步对称握手（`Authentication1`/`Authentication2`）结合 8 字节 `IDm`、16 位 `ServiceCode` 与单调写计数器（`WCNT`）完成读卡器与卡片双向认证。请用纯 C++17 标准库构建可嵌入读卡器安全模块与卡端仿真层的 FeliCa 认证状态机，供非接触射频会话层调用。

状态机按大端序编解码 `Polling`、`Authentication1`（`IDm`、`NodeCodeList`、`ServiceCodeList`、挑战 `M1c`/`M2c`）、`Authentication1Response`（加密 `M2r`/`M3r`）、`Authentication2`（加密 `M3c`）、`Authentication2Response` 及 `ReadWithMAC`/`WriteWithMAC`（24 位 `WCNT` 与 8 字节截断 CMAC），纯 C++17 自实现 AES-128-CBC、AES-128-CMAC 与 `SK1`/`SK2` 会话密钥派生。

核心认证不变量：
1. 两步单向状态与防反射：严格按 `IDLE -> AUTH1_SENT -> AUTHENTICATED` 推进，未完成 `Authentication2` 禁止加密读写；`M2r`/`M3c` 绑定 `IDm`、`ServiceCodeList` 与方向常量，常量时间比对并拦截密文反射。
2. `ServiceCode` 权限隔离：解析低 6 位属性区分只读、读写、认证写与扣减服务，未在本次 `ServiceCodeList` 授权或越权写一律拒绝。
3. 24 位 `WCNT` 防重放与耗尽锁止：`WriteWithMAC` 强制 `WCNT == local_WCNT + 1`，MAC 绑定 `IDm`/`ServiceCode`/块号/`WCNT`/数据；拦截重放、跳跃及 `0xFFFFFF` 耗尽。
4. 断链与连错清零：更换 `IDm`、超时或连错达阈值立即回退 `IDLE` 并清零 `SK1`/`SK2`。

提供 C++17 源码、构建配置与单元测试，覆盖双向握手、反射拦截、越权 `ServiceCode` 拒收、`WCNT` 重放与耗尽锁止及连错清零。
