无线 Mesh 与边缘 Overlay 节点部署 Babel 路由协议后，若未校验报文尾部认证字段，邻近节点便能注入虚假度量或重放历史路由撤回帧。请编写供路由转发引擎嵌入的 C++17 Babel MAC 认证库（RFC 8967），无第三方依赖，在标准库之上自实现 HMAC-SHA-256。

解析层需读取 Babel 4 字节首部（Magic=42、Version=2、Body Length）、主体 TLV 序列与紧随其后的 Packet Trailer，精准拆出 PC TLV（Type 16，含 32 位 Packet Counter 与变长 Index）、MAC TLV（Type 17）以及 Challenge Request/Reply TLV（Type 18/19）。认证输入涵盖 IPv4/IPv6 地址与端口伪首部、Babel 首部、主体与除 MAC TLV 外的尾部字节，并在多密钥组共存时逐一做常量时间比对。状态表为各邻居维护（Index, PC）防重放基线，遇重启或 Index 变化强制通过 Challenge Request/Reply 握手确认新鲜度，阻断无 PC 裸包、PC 回退、Index 伪造跳变、Trailer 截断走私及超频 Challenge 泛洪。仓库需含 CMake 构建与单元测试，检验正常转发认证、重启挑战恢复及重放拒绝。
