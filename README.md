撮合引擎与低延迟行情网关在零拷贝解码不可信对端发来的 FIX SBE（Simple Binary Encoding 2.0）二进制报文时，恶意篡改根块长度、嵌套重复组头和变长数据段极易引发越界读、字段走私与重复组放大拒绝服务。请用 C++17 纯标准库实现可嵌入报文接入管线的 SBE 安全校验与阻断库，供前端解码器在路由前调用。

不可信输入为小端序 SBE 原始帧：8 字节消息头含 `blockLength`、`templateId`、`schemaId` 与 `version`，随后依次为固定根块、可嵌套重复组（每组由 `groupSizeEncoding` 引导，含 `blockLength`、`numInGroup`、`numGroups`、`numVarDataFields`）及尾部 `varDataEncoding` 变长字段。库支持调用方注册静态模板元数据（最小演进块长、最大 `numInGroup`、嵌套层级与变长上限）。

必须阻断的攻击向量：
1. 头与块演进走私：校验 `schemaId`/`templateId` 与帧长不小于 `8 + blockLength`；拦截 `blockLength` 小于模板最小必选长度或超出剩余缓冲，以及演进保留区夹带越界数据的帧。
2. 嵌套重复组乘积溢出与空转放大：使用无符号安全乘法检查 `numInGroup * groupBlockLength` 防 64 位回绕；阻断内层组声明与模板不符、`numInGroup` 或深度超限，以及 `groupBlockLength == 0` 搭配巨大 `numInGroup` 的空转攻击。
3. 变长段越界与尾随走私：逐项校验 `varDataEncoding` 长度防回绕且不越界，拒绝解码完成后残留未消费字节的拼接帧，并返回出错类别、偏移与嵌套路径。

交付 C++17 源码、头文件、构建配置与对抗性单元测试，区分合法多层演进 SBE 报文与上述各类恶意载荷。
