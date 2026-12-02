工业移动终端在跨无线网漫游时通过 HIPv2（Host Identity Protocol v2，RFC 7401）维持端到端密码学主机标识。边界安全网关在响应公网到达的 HIPv2 Base Exchange（I1/R1/I2/R2）与 UPDATE 报文前，若未对参数升序规则、ORCHIDv2 主机标识绑定与拼图（Puzzle）难度逐项核验，攻击者就能借参数乱序绕过签名覆盖范围、用廉价伪造 I2 耗尽网关密钥交换算力，或冒充合法终端 HIT 接管隧道。请为网关 HIPv2 协议引擎开发一套可嵌入的 C++17 核验库，零外部依赖，通过 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译。

头部解析器校验 40 字节 HIPv2 公共头：Next Header（59 表示无后续净荷）、Header Length（以 8 字节为单位且不含首 8 字节，故报文总长须精确等于 `(HeaderLength + 1) * 8`）、Packet Type（I1=1、R1=2、I2=3、R2=4、UPDATE=16、CLOSE=18）、Version=2、16 位伪头校验和、Controls 保留位为 0、128 位 Sender's HIT 与 Receiver's HIT。随后解析 TLV 参数链（16 位 Type、16 位 Length、Value 及补齐至 8 字节倍数的填充字节）：必须强制执行 RFC 7401 §5.2.1 参数 Type 严格升序约束，拒绝任何乱序、非可重复参数的重复出现以及非零填充字节；遇到未识别参数时，若 Type 为奇数（Critical Bit=1）必须直接拒收。

密码学与防 DoS 核验模块内置纯 C++17 SHA-256 与 HMAC-SHA256：针对 Sender's HIT，验证其具备 ORCHIDv2 28 位前缀 `2001:0020::/28`，并在收到 `HOST_ID`（Type 705）后重新派生 ORCHIDv2 哈希确认与 Sender's HIT 逐位一致，杜绝身份冒用；针对 I2 报文中的 `SOLUTION`（Type 321）与可选 `R1_COUNTER`（Type 128），核对当前有效拼图代次（拒绝过期或重放的 `(I, J)` 解），验证 `SHA-256(I || HIT-I || HIT-R || J)` 尾部至少包含 `K` 个连续零比特（K 由策略设定下限，防难度降级）；针对 `HIP_MAC`（Type 61505）与 `HIP_SIGNATURE_2`（Type 61697，验签由调用方注入回调），严格按 RFC 7401 §6.3.1 截取 `HIP_MAC` 之前的报文区间、清零校验和并回算对应的 Header Length 后再验算 HMAC。

请提供 Base Exchange 状态机、拼图代次管理与报文核验接口，附带构建配置与离线单元测试，覆盖正常 I1→R1→I2→R2 校验、参数乱序与 Critical 未知参数拒绝、ORCHIDv2 HIT 与 HOST_ID 不匹配拦截、拼图难度不足与解重放阻断、非零填充字节与 HMAC 截断范围校验。
