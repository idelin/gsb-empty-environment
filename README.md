智能设备配网控制器在无屏物联网终端入网时，依据 Wi-Fi Easy Connect（DPP）协议执行基于带外引导公钥（Bootstrapping Key）的双向认证与密钥协商。请为 Go 配网配置器（Configurator）与待配网设备（Enrollee）宿主实现可导入的认证状态机包，仅用 Go 标准库，由调用方注入椭圆曲线点运算、AEAD 加解密与带外引导公钥查询接口。

报文与属性布局：DPP 认证帧包含固定头（Crypto Suite、Frame Type：`0`=Authentication Request、`1`=Authentication Response、`2`=Authentication Confirm）及小端 TLV 属性列表（2 字节 Attribute ID、2 字节 Length 与载荷）。核心属性包括 `Responder Bootstrapping Key Hash`（`0x1001`）、`Initiator Bootstrapping Key Hash`（`0x1002`）、`Initiator Protocol Key`（`0x1003`）、`Responder Protocol Key`（`0x100B`）、`Wrapped Data`（`0x1004`）、`Initiator Nonce`（`0x1005`）、`Responder Nonce`（`0x100A`）、`Initiator Capabilities`（`0x1006`）、`Responder Capabilities`（`0x1009`）、`Initiator Authenticating Tag`（`0x1007`）、`Responder Authenticating Tag`（`0x1008`）与 `DPP Status`（`0x1000`）。三步交互按请求、响应、确认顺序派生中间密钥 `k1`、`k2` 与最终会话密钥 `ke`，并校验双向认证标签 `I-auth` 与 `R-auth`。

攻击模型与安全不变量：中间人或伪造配置器可能实施以下攻击：（1）在认证请求中提交非主曲线上的伪造协议公钥或与引导公钥相同的反射公钥；（2）篡改明文 `Capabilities` 角色位（Configurator/Enrollee 混淆）或修改属性顺序与附加未覆盖属性以绕过 AAD 完整性保护；（3）重放旧的 Authentication Request 或 Response 中的 Nonce 与 `Wrapped Data` 诱导状态机回退；（4）在双向引导模式下降级为单向引导认证。组件必须强制核对：所有引导公钥哈希须匹配本地已信任的带外公钥摘要；协议公钥须通过曲线合法性校验且与对端协议公钥不相等；所有明文头与非封装属性按规范纳入 AEAD AAD 校验；`I-auth`/`R-auth` 采用恒定时间比对；严格按 Request->Response->Confirm 迁移，拒绝重放、乱序帧与未知必需属性。

测试要求：编写自包含单元测试，验证单向与双向引导模式下的完整三步认证及 `ke` 一致性，并覆盖伪造引导公钥哈希、反射协议公钥、篡改 `Capabilities` 导致 AAD 校验失败、重放旧帧、双向降级单向与截断 TLV 长度等拒绝用例。
