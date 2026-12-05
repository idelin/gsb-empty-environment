工业物联网接入服务器面向受限终端部署轻量级预共享密钥认证协议 EAP-PAX（RFC 4746）。设计一套供 C++17 接入认证服务直接嵌入的协议处理引擎，零外部依赖，通过调用方注入的密码原语接口完成 MAC_ID 推导、CMAC 校验与加密通道保护。

报文布局按 RFC 4746 定义：头部含 Op-Code（1=PAX_STD-1、2=PAX_STD-2、3=PAX_STD-3、4=PAX_STD-4、5=PAX_SEC-1 至 8=PAX_SEC-4）、Flags（含 CE 加密标志与 MF 标志）、MAC_ID、DHGroup_ID 与 PublicKey_ID。四步标准交换流程为：服务端发送 PAX_STD-1（携带 32 字节随机数 A）；客户端回应 PAX_STD-2（携带随机数 B、客户端身份 CID、可选 ADE 扩展及基于 ICK 计算的 MAC_CK(A, B, CID, ...)）；服务端核验后下发 PAX_STD-3（含 MAC_CK(B, CID, ...) 与可选 ADE）；客户端确认后返回 PAX_STD-4。密钥层级须按规范从共享密钥 AK 与 A、B 派生 MK、ICK、CK 与 EMSK。

攻击模型与防线：针对身份替换、中间人篡改 Flags/MAC_ID 协商位、跨会话重放以及反射随机数攻击，引擎必须执行以下不变量：PAX_STD-2 中若出现 B 等于 A 或长度非 32 字节必须拒收；CID 长度与内容须在 PAX_STD-2 与 PAX_STD-3 间保持一致并纳入完整性校验；所有 MAC 校验采用恒定时间比较，覆盖完整报文头、Flags、协商 ID 与 ADE 载荷；未按 1->2->3->4 严格递进或重放已消费的 EAP Identifier/随机数时立即中止会话并清除临时密钥材料；当收到带 CE 标志的受保护 ADE 时，须先验 MAC 再解密并校验填充与内部类型边界。

测试与交付规范：在单元测试中构建完整的 PAX_STD 四步成功认证、MK/EMSK 双方一致性核对，以及非法 Op-Code 跳转、篡改 MAC_ID/Flags 降级、反射随机数、损坏 ADE 载荷与越界长度字段的拒绝验证，确保纯标准库编译运行。
