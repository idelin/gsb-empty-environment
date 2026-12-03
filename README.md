智能网联汽车车载网关在监控 CAN/DoIP 链路上的 UDS（ISO 14229-1）诊断流时，须实时拦截针对 ECU 刷写与特权接口的入侵。攻击者接入 OBD-II 后，常向 `SecurityAccess(0x27)` 高频试探密钥或借重复弱种子暴破，绕过 `DiagnosticSessionControl(0x10)` 直接调用 `RequestDownload(0x34)`/`WriteMemoryByAddress(0x3D)`/`RoutineControl(0x31)` 越权，或将子功能 bit 7 置 1 持续发送静默 `TesterPresent(0x3E 0x80)` 长期占锁高权限会话。请编写零外部依赖的 C++17 有状态协议检测库，直接接入该车载监控宿主。

核心检测逻辑：
1. **UDS 帧与响应解码**：解析带 64 位毫秒时间戳、源/目的逻辑地址与方向的 PDU 事件，覆盖 `0x10`（Default `0x01`/Programming `0x02`/Extended `0x03`）、`0x11`、`0x27`（奇 RequestSeed、偶 SendKey）、`0x2E`/`0x31`/`0x34`/`0x36`/`0x37`/`0x3D`/`0x3E`、正响应（`SID + 0x40`）与负响应（`0x7F <sid> <NRC>`）；校验最短长度、子功能低 7 位及对不支持抑制位服务的 bit 7 滥用。
2. **会话状态机与权限矩阵**：按 `(client_addr, ecu_addr)` 维护诊断会话、已解锁安全等级与 S3Server 超时（默认 5000ms）；仅在合法 `0x50` 响应后推进会话，超时自动回落 Default 并清除解锁态；据调用方权限矩阵拦截 Default 会话刷写、未达等级调用特权服务及跨会话沿用过期解锁。
3. **`0x27` 暴破、弱种子与抑制占锁**：核对 `RequestSeed -> SendKey` 配对，检出未求种直发 Key、跨等级混用、全零 Key、连续 `NRC 0x35/0x36` 超阈及无视 `NRC 0x37` 惩罚延迟重试；识别非零重复或线性递增弱种子，拦截高频静默 `0x3E 0x80` 长期占锁与非白名单地址会话劫持。

公开 `UdsFirewallPolicy`、`UdsPduEvent`、`UdsAlert` 与 `UdsSessionGuard`，附 CMake 配置与测试集，验证合规解锁刷写及 S3 超时越权、未求种发 Key、暴破、弱种子、静默占锁和非法接管场景。
