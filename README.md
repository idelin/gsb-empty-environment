星地测控地面站前处理模块在解调遥测（TM）与遥控（TC）传输帧时，面临指令注入、旧帧重放与密钥生命周期错位风险，需要一套可嵌入的纯 C++17 标准库空间数据链路安全引擎供地面站前处理模块直接调用，按 CCSDS 355.0-B-2（Space Data Link Security Protocol）完成帧级密码学保护与安全关联（SA）状态裁决，不引入任何第三方密码库。

帧结构与密码原语要求：在内存中解析并构造 CCSDS Transfer Frame 主头（含版本号、Spacecraft ID、Virtual Channel ID、Frame Length 等字段）、紧随主头的 Security Header（大端 16 位 SPI、定长初始化向量 IV 或大端 64 位序列号 SN）以及帧尾 Security Trailer（认证标签 MAC）。引擎内部自行实现 AES-128-GCM（支持认证加密模式，密文覆盖数据区，AAD 严格绑定主头固定字段与 Security Header，且须按规范掩码掉经链路允许变化的帧计数/空闲位）与 AES-128-CMAC（支持纯认证模式，覆盖 AAD 与明文数据区）。解析器必须校验帧总长不小于主头、Security Header 与 Security Trailer 长度之和，且对截断帧、未知 SPI 与安全模式不匹配帧立即返回结构化错误。

安全关联生命周期与防重放不变量：引擎维护按 SPI 索引的 SA 表，每个 SA 遵循 Unkeyed -> Keyed -> Operational -> Expired 有限状态机，且显式绑定允许的（Spacecraft ID, Virtual Channel ID）集合与服务类型（仅认证、仅加密或认证加密，默认禁止纯加密无认证降级）。非 Operational 状态的 SA 严禁用于正常业务帧加解密；同一帧若携带与 SA 绑定不符的 VCID 或 SCID，必须在解密前即刻拒绝。接收端为每个 Operational SA 维护可配置宽度（1 至 1024）的抗重放滑动窗口与最高已认证 SN：采用先认证后解密原则，只有 MAC/GCM 标签经常量时间校验通过后，才允许推进窗口并释放明文；若认证失败，必须清零输出明文缓冲区并保持窗口与状态机零变更。对于落入窗口左侧的过期 SN、窗口内已标记的重复 SN，以及达到预设最大帧数阈值（SN 上限前强制锁定，禁止 64 位回绕复用同一 IV）的帧，必须全部拦截。同时提供控制面 SA 密钥重注（Rekey）与过期退役接口，新旧 SPI 切换期间允许短暂双 SA 并存，一旦触发 Expire 或 Delete 立即擦除内存密钥材料并拒绝旧 SPI 后续帧。

随源码提供自包含单元测试集，验证 AES-128-GCM 与 AES-128-CMAC 标准测试向量、跨 VCID 越权帧拦截、先认证后解密及失败缓冲区清零、乱序到达与窗口边界抗重放、SN 耗尽防回绕锁定以及 SA 状态机全路径跃迁，确保在 macOS C++17 环境下零外部依赖一键编译通过。
