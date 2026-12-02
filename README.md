城域网伪线（Pseudowire）接入网关使用 L2TPv3（RFC 3931）承载跨站点二层专线。由于控制面与数据面共享底层 IP/UDP 通道，若网关解封装逻辑未能严格分离 Session ID 为 0 的控制报文与非零的数据报文、或对数据面 64 位 Cookie 与控制面 Message Digest AVP 校验存在盲区，攻击者即可实施跨租户二层帧注入、劫持控制连接或利用隐藏 AVP（Hidden AVP）长度畸形触发越界读取。请为伪线网关接入引擎编写一套可嵌入的 C++17 L2TPv3 安全核验库，零第三方依赖，满足 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警。

数据面路径解析 32 位 Session ID（必须非零且命中已激活会话表）、按会话协商配置读取 0/32/64 位 Cookie（启用强校验策略时强制 64 位 Cookie 常量时间比对，并绑定隧道对端源 IP 以防跨会话借用），以及可选 L2-Specific Sublayer（S 位控制 24 位 Sequence Number 的单调滑动窗口防重放，处理 24 位无符号回绕）。控制面路径要求 Session ID 严格为 0，随后解析 12 字节控制头（T=1、L=1、S=1、Version=3、Message Length、32 位 Control Connection ID、16 位 Ns 与 Nr），按 RFC 3931 模 2^16 空间验证 Ns/Nr 窗口连续性，拒绝重放或超前窗口外的伪造控制帧。

控制报文 AVP 解析器须完整校验每个 AVP 的 6 字节头（M 强制位、H 隐藏位、4 位保留须为 0、10 位 AVP Length >= 6 且不越界、Vendor ID、Attribute Type）。重点实现两项核心安全机制：其一，当出现未知 Attribute Type 且 M=1 时必须返回强制拒绝（要求上层发送 StopCCN），严禁静默忽略；其二，针对 H=1 的隐藏 AVP，必须确认此前同一控制报文中已出现有效的 `Random Vector` AVP（Type 36），在库内用共享密钥、Attribute Type 与 Random Vector 按 RFC 3931 §5.4.1 迭代 SHA-256 掩码异或还原明文，并严格校验还原后前 2 字节声明的真实长度不超过隐藏载荷总长且不产生下溢。对携带 `Message Digest` AVP（Type 59）的控制报文，须按 RFC 3931 §5.4.3 对清零摘要字段后的整帧控制报文结合共享密钥与会话 Nonce 计算 HMAC-SHA256 验证完整性。

对外暴露控制连接状态机、伪线会话 Cookie 绑定与单帧核验接口，附带构建配置和离线单元测试，覆盖数据面 64 位 Cookie 劫持阻断、Session ID=0 跨面混淆、隐藏 AVP 正常解掩码与缺失 Random Vector/长度畸形拒绝、M=1 未知 AVP 拦截、AVP 59 摘要篡改与 Ns 跨 `0xFFFF` 回绕防重放。
