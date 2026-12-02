运营商级 NAT（CGNAT）与家庭网关运行端口控制协议 PCP（RFC 6887），允许内网主机动态申请或续期外网端口映射（`MAP`）与对端映射（`PEER`），但在多客户端争抢同一外网端口、服务端重启引发 Epoch 时间倒退跳变及 `Mapping Nonce` 校验冲突时，极易泄露他人映射或让客户端永久失步。请为 CGNAT 控制面实现可导入的 Go PCP 协议编解码与映射表管理包（仅用标准库）。包需按 RFC 6887 编解码请求/响应头（Version、Opcode、Result Code、Lifetime、Epoch Time、128 位 IPv4 映射 IPv6 地址）与 `MAP`/`PEER` 载荷及 `PREFER_FAILURE`/`FILTER` 选项；在映射表中严格按 `(InternalAddr, Protocol, InternalPort, MappingNonce)` 校验所有权（不同 Nonce 冲突返回 `NOT_AUTHORIZED` 或在 `PREFER_FAILURE` 下返回 `CANNOT_PROVIDE_EXTERNAL`），处理客户端 `Lifetime=0` 精准删除单个或全量映射，以及服务端重启后 Epoch 重置通告与客户端快速重同步。通过端口争抢、Nonce 伪造拦截、FILTER 白名单与 Epoch 跳变测试验证映射隔离与协议合规。

## Go 实现

`pcp/` 是仅依赖 Go 标准库的可导入包：

```go
import "prescreen.local/ps-523d9a6c13/pcp"

server := pcp.NewServer(pcp.DefaultConfig())
nonce := pcp.MustNewNonce()
request := pcp.NewMapRequest(
    pcp.AddressFromIP(net.ParseIP("10.0.0.1")),
    nonce, 17, 8080, 45000, 300,
    pcp.PreferFailureOption(),
    pcp.NewFilterOption(pcp.AddressFromIP(net.ParseIP("203.0.113.5")), 5000),
)
response := server.HandleMessage(request)
packet, _ := response.Encode()
```

关键入口：

- `pcp.Decode` / `Message.Encode`：RFC 6887 头、`MAP`/`PEER` 固定载荷、选项 TLV 与 128 位 IPv4-mapped IPv6 地址。
- `pcp.Table`：按 `(InternalAddr, Protocol, InternalPort, MappingNonce)` 管理所有权，并维护内部身份、外网端点和客户端索引。
- `pcp.Server`：处理端口争抢、Nonce 鉴权、`PREFER_FAILURE`、多 `FILTER` 白名单、`Lifetime=0` 删除和错误响应。
- `pcp.EpochClock` / `pcp.EpochTracker` / `pcp.ClientSession`：服务端 Epoch 重置、倒退检测和使用旧外网端点快速重同步。

运行验证：

```sh
go test ./...
go test -race ./pcp
go vet ./...
```
