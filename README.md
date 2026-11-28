电信信令网与内核旁路传输网关在接入 SCTP（RFC 4960）连接时，需要防御攻击者通过伪造 `Verification Tag`、构造未按 4 字节对齐或长度不足的畸形 Chunk、重放过期 `STATE COOKIE` 绕过四次握手、或在多宿主（Multihoming）`INIT` 中夹带第三方受害者 IP 实施跨源流量劫持与放大攻击。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，自行实现 CRC32C 与 HMAC-SHA256，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **12 字节 SCTP 公共头与 CRC32C 及 Chunk 链严格解析**：解析大端公共头（源/目的端口非零、`Verification Tag`、32 位 `Checksum`），将 Checksum 置零后计算完整分组的 Castagnoli CRC32C 并比对；顺序解析分组内所有 TLV Chunk（1 字节 `Type`、1 字节 `Flags`、2 字节 `Length >= 4`），严格按 4 字节边界步进且校验 1–3 字节填充位（Padding）必须全 0（非零填充记为隐蔽信道/走私违例），拒绝长度越界、最后一项残留不足 4 字节的尾部截断；强制校验握手阶段约束：`INIT`（Type 1）分组的公共头 `Verification Tag` 必须为 0 且分组内不得与其他 Chunk 捆绑，`INIT ACK`（Type 2）与 `COOKIE ECHO`（Type 10）不得出现于非法组合。
2. **无状态 HMAC-SHA256 `STATE COOKIE` 签发与防重放四次握手状态机**：解析 `INIT` 参数（Initiate Tag 非零、`a_rwnd >= 1500`、入/出流数非零、Initial TSN 及多宿主 IPv4/IPv6 地址参数），签发绑定双方端口、Initiate Tag、Peer Tag、对端 IP 集合、过期时间与 HMAC-SHA256 标签的 `STATE COOKIE`；在收到 `COOKIE ECHO` 时验证 `Verification Tag` 匹配、HMAC 完整、未过期且未被重放，拒绝跨源 IP 偷渡使用他人 Cookie 或篡改任意关联参数。
3. **多宿主源地址边界校验与防反射攻击策略**：对已建立的关联（Association）仅允许来自协商白名单 IP 集合内的分组（且在 `INIT` 中拒绝将组播、环回或非授权网段 IP 混入多宿主地址列表以实施对第三方主机的反射放大）；对 `DATA` Chunk 维护 32 位回绕安全的 TSN（Transmission Sequence Number）防重放滑动窗口。

交付头文件、源码、构建配置与单元测试，覆盖合法四次握手与 CRC32C 校验、`INIT` Tag 非零或捆绑其他 Chunk 拒绝、非零 4 字节 Padding 走私、篡改/过期/跨 IP 重放 Cookie 拦截、多宿主注入第三方 IP 阻断及 32 位 TSN 回绕重放检测等场景。
