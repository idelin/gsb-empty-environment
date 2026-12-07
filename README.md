智能楼宇网关在转发 KNX 总线报文时，如果缺少严谨的安全帧验证，攻击者即可重放门禁开关指令或伪造多播同步包拉低接收序号。需要编写一个接入嵌入式楼宇控制宿主的 C++17 KNX Data Secure 帧防护库，全部代码基于 C++17 标准库并自包含 AES-128-CCM 与 CBC-MAC 实现，零外部依赖。

实现须解析 KNX 扩展帧及 APCI 为 0x03F1 的 S-A_Data、S-A_Sync_Req、S-A_Sync_Res 报文，提取 SCF（含 Tool Access 与 System Broadcast 标志）、48 位序列号 SeqNo、密文载荷及 32 位截断 MAC；由源个体地址、目的组/个体地址、扩展帧控制字节与 SeqNo 拼装 128 位 B0/Ctr0 Nonce 完成加解密与校验。同时构建基于随机挑战的 S-A_Sync_Req/Res 失步同步状态机，按（源地址，密钥槽）强制 48 位 SeqNo 单调递增，拒绝序号回退、跨组地址 MAC 重放、SCF 提权篡改与截断填充。附 CMake 构建脚本及单元测试，覆盖单播/组播收发、挑战同步恢复与篡改重放拦截。
