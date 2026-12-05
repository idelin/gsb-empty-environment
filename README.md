运营商 Wi-Fi 认证网关在基于 SIM 卡的蜂窝卸载认证中运行 EAP-SIM（RFC 4186）。请为 C++17 认证网关模块设计可嵌入的协议状态机与属性解析库，仅依赖标准库，由调用方注入 GSM 三元组（RAND/SRES/Kc）提供接口及 SHA-1/HMAC/AES-CBC 密码原语。

报文与属性格式：EAP-SIM 报文头包含 Subtype（10=SIM/Start、11=SIM/Challenge、12=SIM/Notification、13=SIM/Re-authentication）及 2 字节保留域（须为 0），其后为一系列 4 字节对齐的 TLV 属性（1 字节 Type、1 字节 Length 以 4 字节为单位，Length=0 非法）。完整认证流程涵盖 SIM/Start 版本列表协商（`AT_VERSION_LIST`、`AT_SELECTED_VERSION`、`AT_NONCE_MT`、`AT_PERMANENT_ID_REQ`）与 SIM/Challenge（`AT_RAND` 含 2 或 3 组 16 字节挑战值、`AT_MAC`）；快重连流程使用 `AT_ENCR_DATA` 内的 `AT_COUNTER`、`AT_NONCE_S` 与 `AT_NEXT_REAUTH_ID`。

攻击模型与安全不变量：攻击者可能构造重复的 RAND 挑战值以降低有效密钥熵（RFC 4186 明确禁止 `AT_RAND` 中出现相同 RAND 或少于 2 组），或在 `SIM/Start` 中实施版本降级（选择不在服务端 `AT_VERSION_LIST` 内的版本），或重复提交未知/重复属性、篡改 `AT_MAC` 覆盖范围（`AT_MAC` 计算须覆盖完整 EAP 报文并将 MAC 值域置零，外加 `NONCE_MT` 或 `SRES` 列表），或在快重连中重放旧的 `AT_COUNTER` 计数器。库必须保证：严格检查属性长度与对齐、拒绝重复出现的单值属性与未识别的不可跳过属性（Type <= 127）；验证 `AT_RAND` 包含 2–3 个互不相同的 16 字节随机值；`AT_SELECTED_VERSION` 必须属于服务端通告的版本列表且参与 MK 派生；快重连时强制校验解密后的 `AT_COUNTER` 严格大于上次已确认值，发现 `AT_COUNTER_TOO_SMALL` 时拒绝快重连并触发完整认证。

验证要求：提供自包含单元测试，验证完整认证与快重连两条路径的密钥派生与 `AT_MAC` 恒定时间校验，以及重复 RAND、版本降级、属性长度越界、非法不可跳过属性、伪造 `AT_MAC` 与快重连计数器回退的准确拦截。
