数字广播条件接收前端采用 DVB SimulCrypt（ETSI TS 103 197）在加扰控制系统（SCS）与 ECMG 间交互控制字（`CW`）与加密 ECM，若缺少规范 TLV 校验与状态机门禁，攻击者可注入伪造 `CW_provision` 或重放旧加密周期窃取授权。请用纯 C++17 标准库实现可嵌入前端安全网关的 SimulCrypt 认证与状态机库，供传输会话层调用。

库须按大端序编解码版本 `0x03` 报文头（1 字节 `version`、2 字节 `message_type`、`message_length`）及变长 TLV（2 字节 `parameter_type`/`parameter_length`），支持通道层（`channel_setup`/`test`/`status`/`close`）、流层（`stream_setup`/`status`/`close`）与控制字层（`CW_provision`/`ECM_response`），并自实现 HMAC-SHA256 校验扩展认证 TLV。

核心安全不变量：
1. 双层生命周期门禁：`ECM_stream_id` 须依附已建 `ECM_channel_id`；未建通或已关闭收到 `CW_provision` 一律拒收；通道关闭时级联销毁全部流上下文并清零内存 `CW`。
2. 16 位 `CP_number` 防重放：按 `(ECM_channel_id, ECM_stream_id)` 跟踪 16 位 `CP_number` 模回绕窗口（`0xFFFF -> 0x0000`），拦截重复、旧周期或超窗跳跃；校验 `CW_encryption` 数与 `CW_per_msg` 一致。
3. 规范 TLV 防走私：拒绝报文总长与子 TLV 累加不符、尾随冗余、关键参数（`ECM_channel_id`/`CP_number`/`access_criteria`）重复遮蔽或零长 `CW`。
4. 常量时间认证：HMAC-SHA256 覆盖报文头及全部规范 TLV 字节，常量时间比对；失败立即丢弃且不推进 `CP_number`。

附带 C++17 源码、构建配置与单元测试，覆盖通道/流生命周期、`CP_number` 回绕重放阻断、重复 TLV 走私拦截及 `CW` 清零。
