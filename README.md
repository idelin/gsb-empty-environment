5G 核心网 SMF 与 UPF 之间的 N4 接口通过 PFCP（3GPP TS 29.244）下发数据面转发规则。一旦某个边缘 SMF 或中间链路被攻陷，攻击者便可能向 UPF 发送畸形嵌套 Grouped IE、越权修改其他租户 SEID 对应的会话规则，或通过构造恶意 FAR 将用户流量重定向至核心网内部管理面。需要为 UPF N4 控制面接入层打造一套嵌入式 C++17 PFCP 协议核验库，零外部依赖，支持 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译无告警。

报文头解码须严格区分节点级消息（S=0，8 字节头：Version=1、Spare=0、MP/S 标志、Message Type、16 位 Message Length、24 位 Sequence Number、Spare）与会话级消息（S=1，16 字节头：在 Message Length 后插入 64 位 SEID，再接 24 位 Sequence Number 与可选 Message Priority）。Message Length 统计的是该字段之后的全部字节数，任何长度溢出、尾部残余字节，或节点类消息（如 Heartbeat、Association Setup/Release）误置 S=1、会话类消息（Session Establishment/Modification/Deletion）误置 S=0 的情况均须拒绝。

IE 解析引擎需完整处理标准 IE（Type 最高位为 0）与厂商扩展 IE（Type 最高位 0x8000 为 1，额外携带 2 字节 Enterprise ID），并针对 Grouped IE（重点实现 `Create PDR`、`PDI`、`Create FAR`、`Forwarding Parameters`、`Outer Header Creation`）实施递归边界与最大嵌套深度硬限制：子 IE 的声明长度绝不允许突破父 Grouped IE 边界，禁止同会话内重复 PDR ID 或 FAR ID 覆盖造成规则遮蔽，且所有 PDR 引用的 FAR ID 必须真实存在。

会话安全状态机须维护 `(Association Node ID, Recovery Time Stamp)` 与 `(SEID, 所属租户/SMF Node ID)` 绑定：检测 24 位 Sequence Number 的跨 `0xFFFFFF` 回绕与重放；拒绝 Recovery Time Stamp 倒退的伪造关联重置；拦截跨 SMF Node ID 修改或删除他人 SEID 的越权操作；对 `Forwarding Parameters` 中的 `Destination Interface` 与 `Outer Header Creation` 目的地址执行白名单网段核验，阻断将核心面或跨租户内网设为转发目标的流量劫持。

库接口需涵盖关联建立、会话规则核验与结构化诊断错误输出，并附带可独立编译运行的离线单元测试集与构建文件，完整验证正常建链/改规则、S 标志错配、Grouped IE 越界嵌套、重复 PDR/FAR 遮蔽、跨租户 SEID 越权及非法 FAR 外层头重定向拦截。
