为跨云 IPsec VPN 边缘网关实现可导入的 Go IKEv2 协议安全解析与状态机包（仅使用 Go 标准库、零第三方依赖，供网关 IKE 协商引擎直接调用）：
1. 按 RFC 7296 第 3.1 与 3.2 节解析 28 字节 IKE Header（8B Initiator SPI、8B Responder SPI、Next Payload、Version 0x20、Exchange Type、Flags、Message ID、4B Length）及后续通用载荷链，严格校验载荷链总长度与报文头一致、拒绝 Critical 标志置位的未知载荷类型，并拦截载荷后附带的尾部走私字节或空输入。
2. 实现无状态 COOKIE（Notify 类型 16390）防反射放大机制：基于轮换密钥、Initiator SPI、客户端源地址与 Nonce 计算 HMAC-SHA256 令牌；在 IKE_SA_INIT 阶段要求 Responder SPI 为全零，未携带有效 Cookie 时仅回发紧凑 Notify 响应以严格压低放大比，并拒绝过期或跨源复用的 Cookie。
3. 解析 SA 载荷中的 Proposal 与 Transform 子结构并实施安全基线防降级门禁，拦截包含弱加密算法、弱完整性算法、弱 DH 组或截断多提议诱导降级的协商请求，同时按 RFC 7296 第 2.3 节维护 Initiator/Responder Message ID 滑动窗口防重放。
提供完整的 go test -race 单元测试，覆盖合法 IKE_SA_INIT 往返、Cookie 轮换与伪造拦截、Critical 未知载荷拒收、弱 Transform 降级攻击、长度越界/尾部残留字节与并发 Message ID 窗口防重放。

## 实现：ikev2 包

`ikev2/` 是零第三方依赖（仅 Go 标准库）的 IKEv2 (RFC 7296) 安全解析与状态机包，
供网关 IKE 协商引擎直接导入调用。

### 模块划分

- `ikev2/message.go` — 28 字节 IKE Header（RFC 7296 3.1）与通用载荷链（3.2）解析；
  严格校验 Header Length 与实际报文一致、拒绝 Critical 未知载荷、拦截尾部走私字节与空输入。
- `ikev2/cookie.go` — 无状态 COOKIE（Notify 16390）防反射放大：双轮换 HMAC-SHA256
  密钥，令牌绑定 Initiator SPI、客户端源 IP 与服务器下发的 Nonce，含 TTL 过期校验。
- `ikev2/sa.go` — SA 载荷 Proposal/Transform 子结构解析与安全基线 `Policy` 门禁，
  拦截弱加密/弱完整性/弱 PRF/弱 DH 组、AES 短密钥、非法 INTEG NONE 与截断式多提议降级。
- `ikev2/replay.go` — RFC 7296 2.3 的 32 位 Message ID 滑动窗口位图（支持 2^32 回绕），
  `ReplayPair` 维护 Initiator/Responder 两个独立方向，全部方法并发安全。
- `ikev2/engine.go` — 串联上述组件的状态机：IKE_SA_INIT（强制 Responder SPI 全零、
  紧凑 Cookie 挑战）→ IKE_AUTH → CREATE_CHILD_SA/INFORMATIONAL 的状态流转与防重放。
- `ikev2/notify.go`、`ikev2/const.go`、`ikev2/errors.go` — Notify 编解码、协议常量
  与哨兵错误（可用 `errors.Is` 精确分类攻击类型）。

### 运行测试

```
go test -race -count=1 ./...
```

测试覆盖：合法 IKE_SA_INIT 往返、Cookie 轮换/伪造/跨源复用/过期、Critical 未知载荷
拒收、弱 Transform 与多提议降级、长度越界/尾部残留/空输入、以及并发 Message ID 窗口防重放。
