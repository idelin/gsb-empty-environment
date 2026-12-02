光传送网（OTN/WDM）GMPLS 控制器通过 LMP（Link Management Protocol，RFC 4204）维护控制通道保活并自动核对底层物理光纤链路映射。若控制器收包逻辑对 Hello 序列号跳零回绕、CCDown 标志或链路验证会话 `Verify_ID` 缺乏严格防护，攻击者不仅能伪造 `CCDown` 瞬间中断带外控制通道，还能在 `BeginVerify`/`Test` 阶段向受害 TE 链路注入非法光纤映射，导致高密业务被错误交叉连接。需要为 GMPLS 控制器实现一套可嵌入的 C++17 LMP 协议核验库，零外部依赖，在 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 下无告警编译。

线协议解析须精确校验 12 字节 LMP 公共头（Version=1、Flags 含 `CCDown` 与 `LMP_Restart`、Msg Type 覆盖 Config=1/ConfigAck=2/ConfigNack=3/Hello=4/BeginVerify=5/BeginVerifyAck=6/EndVerify=8/Test=10/TestStatusSuccess=11/LinkSummary=13、16 位 LMP Length 须为 4 字节对齐且不越界），以及其后连续的 4 字节对齐对象（N 协商位、C-Type、Class-Num、16 位 Object Length >= 4）。支持解析 `CC_ID`、`NODE_ID`、`MESSAGE_ID`/`MESSAGE_ID_ACK`、`HELLO`（32 位 `TxSeqNum` 与 `RcvSeqNum`）、`BEGIN_VERIFY`（`Verify_Interval`、`Number_of_Data_Links`）、`VERIFY_ID`、`TE_LINK`、`DATA_LINK` 以及自定义完整性认证对象（Class 250，含 Key ID 与 32 字节 HMAC-SHA256 摘要，库内自实现 HMAC-SHA256 并在计算前清零摘要区）。

控制通道保活与状态机须严格遵循 RFC 4204 §12.4：每个控制通道绑定 `(Local_CC_ID, Remote_CC_ID, 授权对端 NODE_ID)`，Hello 报文中的 `TxSeqNum` 绝不允许为 `0`，无符号 32 位递增跨越 `0xFFFFFFFF` 时必须跳过 `0` 直接回绕至 `1`，且接收端须在环形序列窗口内拒收重放或倒退的 `TxSeqNum`；仅在通过完整性认证且 `NODE_ID`/`CC_ID` 严格匹配的前提下才受理 `CCDown` 状态迁移或 `Config` 参数协商；对 `Config`/`LinkSummary` 的 `MESSAGE_ID` 强制单调防重放。

链路验证安全边界方面，`BeginVerify` 仅允许为已登记的合法 TE 链路开启验证窗口并分配唯一 `Verify_ID` 与期望数据链路数上限；收到 `Test` 报文时必须核对 `Verify_ID` 处于活跃验证窗口且归属同一对端 `NODE_ID`，严禁跨 TE 链路冒用 `Verify_ID` 或超过 `Number_of_Data_Links` 注入未授权接口 ID；在 `LinkSummary` 阶段核对所有声称的 `DATA_LINK` 均已通过本轮验证。

请提供控制通道与链路验证状态机接口、构建配置及离线单元测试，覆盖正常 Config/Hello/BeginVerify/Test/LinkSummary 闭环、Hello `TxSeqNum=0` 与跨 `0xFFFFFFFF` 跳零回绕、伪造 `CCDown` 拦截、HMAC 篡改与跨 TE 链路 `Verify_ID` 注入阻断。
