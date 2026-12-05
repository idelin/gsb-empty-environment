发卡行访问控制服务器（ACS）与 3DS SDK 在支付持卡人身份核验期间按 EMV 3-D Secure 2.x（3DS2）协议执行认证请求（AReq/ARes）与挑战交互（CReq/CRes）。为 C++17 支付风控与 3DS 服务端宿主实现可嵌入的协议状态机与消息绑定库，零外部依赖，JWS 验签与对称加密原语通过调用方接口注入。

协议与字段规范：每笔交易由三元组事务标识（`threeDSServerTransID`、`dsTransID`、`acsTransID`）唯一锚定，并记录协商的 `messageVersion`（如 `2.2.0`）。ARes 中下发的 `acsSignedContent` 为 JWS 结构，其载荷必须包含 `acsEphemPubKey`、`sdkEphemPubKey`、`acsURL` 与 `acsReferenceNumber`。进入挑战流后，每轮 `CReq` 携带 `sdkCounterStoA`（三位十进制零填充序号 `000`–`999`），每轮 `CRes` 携带 `acsCounterAtoS` 及 `transStatus`（`Y`/`N`/`U`/`C`/`R`）与 `challengeCompletionInd`。

攻击模型与拦截不变量：恶意代理或被篡改客户端可能发起以下攻击：（1）在挑战流中重放旧的 `CReq` 或跳号伪造 `sdkCounterStoA` 以绕过一次性口令校验；（2）替换 `acsSignedContent` 中的 `sdkEphemPubKey` 实施密钥替换中间人攻击；（3）将高版本 `messageVersion` 降级或将终态 `N`/`R` 篡改为 `Y`；（4）跨交易混用另一笔订单的 `acsTransID` 或在未完成 `ARes(transStatus=C)` 前直接发起挑战。库必须强制执行：校验 `acsSignedContent` 载荷中的 `sdkEphemPubKey` 与当前会话记录完全一致；三元组事务 ID 在全流程不可变；`sdkCounterStoA` 与 `acsCounterAtoS` 严格按步长 1 单调递增且超界（>999）或回退即中止交易；`challengeCompletionInd=Y` 后禁止再接受任何 `CReq` 并锁定最终 `transStatus`，不允许从终态回迁。

边界与验证要求：覆盖计数器边界（`000`、`998`->`999`、溢出拒收）、格式非法的非三位数字计数、缺失必填事务 ID、公钥不匹配、跨事务重放与状态机非法跳转的单元测试，所有测试在纯标准库环境下自包含运行。
