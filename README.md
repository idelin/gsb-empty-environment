边缘无线网格路由器在复杂多跳环境下使用 Babel（RFC 8966）动态选路，并借助 RFC 8967 的 HMAC 扩展抵御邻接节点路由投毒。实际部署中若协议栈忽略伪头部绑定、错误接受位于报文正文而非拖尾（Trailer）的 HMAC TLV，或未妥善处理重启后的 Challenge-Response 计数器同步，攻击者可将合法路由包跨接口反射，或重放历史 Update 制造路由黑洞。需要为网格路由器守护进程实现一套可嵌入的 C++17 Babel 安全核验库，无第三方依赖，符合 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译标准。

数据包结构校验从 4 字节 Babel 头（Magic=42、Version=2、16 位 Body Length）开始，明确区分 Body（从第 4 字节起长度为 Body Length 的 TLV 区间）与 Trailer（紧随 Body 之后直至 UDP 载荷末尾的认证扩展区间）。必须严格拦截任何在 Body 内夹带 HMAC TLV（Type 16）或长度越界的畸形包，并要求 Pad1（Type 0）之外的全部 TLV（含 Hello、IHU、Router-Id、Next Hop、Update、PC Type 15、Challenge Request Type 17、Challenge Reply Type 18）按 Type/Length 完整对齐。解析 Update 与 Hello 携带的 Sub-TLV 时，若遇到未知 Sub-TLV 且其 Mandatory 位（Type 最高位 0x80）为 1，必须依据 RFC 8966 §4.4 整体丢弃所属父 TLV，绝不允许跳过未知必选子项而部分生效。

认证模块在库内自实现 HMAC-SHA256，严格按照 RFC 8967 §4.1 构造输入：先拼装伪头部（16 字节源 IPv6 地址 + 2 字节源端口 + 16 字节目的 IPv6 地址 + 2 字节目的端口，IPv4 映射为 `::ffff:0:0/96`），再衔接 Babel 报文头、完整 Body 以及 Trailer 中位于首个 HMAC TLV 之前的非 HMAC 拖尾项。支持同一报文拖尾附带多个 HMAC TLV 以实现平滑密钥轮换，只要任一活跃密钥匹配即视为摘要合法，并忽略无法识别的拖尾非 HMAC 项。

防重放状态机以 `(邻居地址, Index)` 为键维护 32 位 Packet Counter（PC）：PC TLV（Type 15）必须存在且 PC 值严格大于该 Index 已记录最大值（不回绕复用同一 Index，耗尽前须切换新 Index）；当遇到未知 Index 或对端重启时，禁止直接接纳该包中的路由 Update，必须生成随机 Nonce 发起 Challenge Request（Type 17），仅在随后收到经合法 HMAC 保护且精确回显同一 Nonce 的 Challenge Reply（Type 18）时才建立新的 `(Index, PC)` 信任基线。

提供邻居密钥表、挑战状态机与报文核验 C++ 接口，配套构建脚本和离线单元测试，覆盖正常多密钥轮换、伪头部源/目的地址篡改反射拦截、HMAC 误放 Body 阻断、Mandatory 未知 Sub-TLV 父项丢弃、PC 重放拦截以及 Challenge-Response 建基线全流程。
