运营商骨干网路由器在运行 IS-IS（ISO/IEC 10589）链路状态路由协议时，若收包引擎未严格执行 RFC 5310 通用加密认证及 RFC 6232 清除源标识（POI）校验，链路上任意失陷节点都可伪造 Remaining Lifetime 为 0 的 LSP Purge 报文瘫痪整片区域，或借由 Fletcher 校验和与 HMAC 计算范围偏差绕过认证。请为路由器控制面收包引擎编写一套可嵌入的 C++17 IS-IS 协议核验库，零第三方依赖，在 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译选项下零警告。

解码器从 IS-IS 公共头（8 字节：IRPD 须为 0x83、Length Indicator、Version/Protocol ID Extension 须为 1、ID Length 须为 0 或 6、PDU Type 仅接受 L1/L2 IIH、L1/L2 LSP、L1/L2 CSNP/PSNP、Version 须为 1、Reserved=0、Max Area Addresses）起步，对 L1/L2 LSP（27 字节定长头）精确提取 PDU Length、Remaining Lifetime、8 字节 LSP ID（System ID + Pseudonode + LSP Number）、32 位 Sequence Number、16 位 ISO Fletcher-16 校验和及 P/ATT/LSPDBOL/IS-Type 位。TLV 列表遍历须确保每个 TLV 的 `2 + Length` 严格位于 PDU Length 内，杜绝长度越界或截断。

密码学与防篡改逻辑须内置纯 C++17 HMAC-SHA-256 与 ISO/IEC 8473 模 255 Fletcher-16 算法（注意校验和字节位置 X/Y 计算与零值判定）。针对认证 TLV（Type 10，Authentication Type=3 表示 Cryptographic Authentication，携带 2 字节 Key ID 与 32 字节 HMAC-SHA-256 摘要），必须严格遵循 RFC 5310 §3.2：计算摘要前将 LSP 的 Checksum 与 Remaining Lifetime 字段清零、将 Authentication TLV 内的摘要字节清零，并按规定将 Apad（`0x878FE1F3` 重复填充）机制或标准 HMAC 密钥派生应用于对应 Key ID，支持平滑密钥轮换窗口；对认证失败的报文一律丢弃且不触碰 LSDB 状态。

针对 LSP 清除与序列号攻击，状态机须实现：收到 Remaining Lifetime=0 的 Purge LSP 时，强制检查是否携带合法的 RFC 6232 POI TLV（Type 13，含发起者 System ID）且认证通过，严禁低序列号 Purge 覆盖本地更高序列号的活跃 LSP，同时对达到 `0xFFFFFFFF` 最大序列号的 LSP 实施回绕锁定而非归零重放；禁止 L1 与 L2 级别 PDU 跨级混入同一 LSDB 分区。

请设计清晰的 LSDB 状态与认证核验接口，提供构建配置及离线单元测试，覆盖正常 L1/L2 LSP 认证入库、Fletcher-16 篡改检测、RFC 5310 密钥轮换、缺失 POI 的伪造 Purge 拦截、序列号回退与 `0xFFFFFFFF` 边界锁定及跨级注入阻断。
