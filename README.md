广域网组播分发中继（AMT Relay）通过 Automatic Multicast Tunneling（RFC 7450）向单播网络中的网关（AMT Gateway）转发组播流，若三方握手缺少严格的 Response MAC 验证，路径外攻击者可伪造源 IP 发送 Membership Update 制造组播放大攻击或伪造 Teardown 中断合法会话。请为 Go 组播中继服务编写仅依赖 Go 标准库的可导入 AMT 协议安全包。包需解析全部 7 类 AMT 二进制报文（Relay Discovery 0x01、Relay Advertisement 0x02、Request 0x03、Membership Query 0x04、Membership Update 0x05、Multicast Data 0x06 与 Teardown 0x07），精确校验保留位、32 位 Request Nonce、48 位 Response MAC 及封装的 IGMPv3/MLDv2 成员报告边界。中继端须以双代次轮换的本地私有密钥（支持当前密钥与上一代宽限密钥）结合网关源 IP、源 UDP 端口与 Request Nonce 计算 HMAC-SHA-256 并截取高 48 位作为无状态 Response MAC；在收到 Membership Update 或 Teardown 时严格常量时间核对 Response MAC 与当前源地址五元组一致，拒绝跨 IP/端口重放旧 MAC、未完成 Request/Query 握手直接注入更新、过期密钥代次、保留位非零走私及单网关超额组播订阅。附 Go 单元测试验证完整握手、密钥平滑轮换、防伪造 Teardown 与防反射拦截。

## 实现说明

根目录即为可导入的 `amt` 包，导入路径为 `formal.local/w08-1a555a571c`，所有运行时代码只使用 Go 标准库。

- `packet.go`：七类 AMT 报文的严格解析与构造，校验版本/类型/长度/保留位、32 位 Nonce、48 位 MAC、Query 的 L/G 标志和 Gateway Address Fields。
- `membership.go`：完整 IPv4/IPv6 封装中的 IGMPv3/MLDv2 报告解析、记录边界校验、校验和辅助，以及测试和中继 Query 可用的报文构造器。
- `keyring.go`：当前/上一代双密钥轮换、HMAC-SHA-256 高 48 位 Response MAC、常量时间双代次校验。
- `guard.go`：Request/Query 会话状态、Update/Teardown 鉴权、源五元组绑定、Teardown 后重放拒绝和单网关组播配额账本。
- `server.go`：可选的标准库 UDP Relay 接收循环与 `ProcessDatagram` 集成入口。
- `*_test.go`：覆盖七类报文、保留位走私、IGMPv3/MLDv2 边界、完整握手、两次密钥轮换后的旧代次失效、伪造/跨端点 Teardown、反射重放和配额限制。

验证命令：

```sh
go vet ./...
go test -count=1 -race ./...
```
