金融低延迟交易机房与 5G 前传网络依赖 IEEE 1588v2.1（PTP）实现亚微秒级授时。若从时钟节点仅校验基础头部而不核验 Clause 16.14 Prong A 定义的 AUTHENTICATION TLV，网络中潜伏的攻击者就能通过伪造高优先级 Announce 报文抢占 Grandmaster 地位，或在 Sync/Follow_Up 中篡改 `correctionField` 与时间戳诱发时钟漂移。请为 PTP 协议栈收包钩子实现一套可嵌入的 C++17 PTPv2.1 安全核验库，零第三方依赖，满足 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译。

报文解析覆盖 34 字节 PTPv2.1 公共头（`majorSdoId`/`messageType`、`minorVersionPTP`/`versionPTP=2`、`messageLength`、`domainNumber`、`minorSdoId`、`flagField`、64 位有符号缩放纳秒 `correctionField`、10 字节 `sourcePortIdentity`、16 位 `sequenceId`、`controlField`、`logMessageInterval`）及 Sync（0x0）、Delay_Req（0x1）、Follow_Up（0x8）、Delay_Resp（0x9）、Announce（0xB）定长消息体。随后遍历 TLV 链（4 字节头：`tlvType` + `lengthField`，要求偶数长度且不越界），定位 `AUTHENTICATION` TLV（`tlvType=0x8000`），解析 `spp`（Security Parameter Pointer）、4 字节 `keyId`、可选 `disclosedKey` 与 16 字节 HMAC-SHA256-128 `icv`。必须拒绝 `AUTHENTICATION` TLV 非尾置、重复出现或尾部夹带未覆盖字节的报文。

密钥与完整性引擎内置纯 C++17 HMAC-SHA256，按 `spp` 绑定的安全策略表执行校验：当 `spp` 策略禁止中间透明时钟修改可变字段（`resField`/`correctionField` 不可变模式）时，ICV 直接覆盖从公共头首字节至 `icv` 之前的全部字节；当策略允许透明时钟累加 `correctionField` 时，仅允许对端白名单域内按规范清零可变域后验证，并校验 `correctionField` 绝对值不得超过策略阈值，阻断时间偏移注入。同时按 `(domainNumber, sourcePortIdentity, messageType)` 维护 16 位 `sequenceId` 环形防重放滑动窗口，精确处理跨 `0xFFFF` 回绕，并针对密钥 `active/next/retired` 三态生命周期拒绝过期或跨 `spp` 混用的 `keyId`。

针对 BMCA 劫持防御，库需校验 Announce 报文中的 `grandmasterPriority1`、`clockClass`、`clockAccuracy` 与 `stepsRemoved`，仅放行属于受信时钟身份白名单且 `stepsRemoved` 未超界的主时钟通告，防止受控节点通过伪造 `priority1=0` 篡位。

交付面向 PTP 协议栈的策略配置与报文核验接口，附带构建文件与离线单元测试，覆盖 Sync/Follow_Up/Announce 认证通过、可变域策略下 `correctionField` 篡改拦截、尾部字节走私、`sequenceId` 跨 `0xFFFF` 回绕防重放、过期 `keyId` 拒绝与非法 Grandmaster 抢占阻断。
