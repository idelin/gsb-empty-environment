# tls13

零外部依赖的 TLS 1.3 传输层基础包，仅使用 Go 标准库。实现范围是安全代理/边缘网关最容易在互操作上出错的四个部分：

- RFC 8446 §7.1 密钥调度：`Early Secret -> Handshake Secret -> Master Secret`、双向握手/应用流量密钥、`finished_key`、`resumption_master_secret`、`traffic upd`。
- RFC 8446 §4.4.1 Transcript Hash：标准 1-RTT、HelloRetryRequest 自动折叠 `ClientHello1` 为 `message_hash`。
- RFC 8446 §5.2/§5.3 记录保护：`iv XOR pad64(seq)` Nonce、5 字节外层头 AAD、零填充、内层 ContentType 恢复、`2^14 + 256` 密文上限。
- RFC 8446 §4.6.3/§7.2 `KeyUpdate`：读写方向独立轮换、序列号归零、`update_requested` 自动生成应答。

支持：

- `TLS_AES_128_GCM_SHA256`
- `TLS_AES_256_GCM_SHA384`

导入路径：

```go
import tls13 "prescreen.local/ps-cbb5310022"
```

## 密钥调度

```go
ks, err := tls13.NewKeySchedule(tls13.TLS_AES_128_GCM_SHA256, nil)
if err != nil {
    return err
}

handshakeSecret, err := ks.DeriveHandshakeSecret(dheSharedSecret)
if err != nil {
    return err
}

// transcriptHash = Transcript-Hash(ClientHello...ServerHello)
hsSecrets, err := ks.DeriveHandshakeTrafficSecrets(transcriptHash)
if err != nil {
    return err
}

finishedKey, err := tls13.FinishedKey(
    tls13.TLS_AES_128_GCM_SHA256,
    hsSecrets.Server,
)
```

`HKDFExpandLabel` 精确编码如下 `HkdfLabel`，也可用 `EncodeHkdfLabel` 单独核对：

```text
uint16 length;
opaque label<7..255> = "tls13 " + Label;
opaque context<0..255> = Context;
```

## 记录层

`DirectionalKeys` 表示一个方向。双向连接应使用 `RecordLayer`，或分别创建读、写方向：

```go
keys, err := tls13.NewDirectionalKeys(tls13.TLS_AES_128_GCM_SHA256, trafficSecret)
record, err := keys.Seal(tls13.ContentTypeApplicationData, payload, 37) // 37 字节零填充

innerType, content, err := peerKeys.Open(record)
```

`Seal`/`Open` 的错误可用 `errors.Is` 判断：

- 全零 `TLSInnerPlaintext`：`ErrUnexpectedMessage`
- 解密后内容超过 16384 字节，或密文记录超过 `2^14 + 256`：`ErrRecordOverflow`
- 序列号到达 `2^64-1`：`ErrSequenceExhausted`
- AEAD 校验失败：`ErrBadRecordMAC`

## 握手状态机

`Handshake` 负责消息顺序、Transcript Hash、HRR 折叠、Finished 校验和密钥阶段迁移。调用方通过 `SetPSK`/`SetSharedSecret` 提供 PSK 与 (EC)DHE 共享密钥；证书内容和签名验证由上层完成。

```go
client, _ := tls13.NewClientHandshake(tls13.TLS_AES_128_GCM_SHA256)
server, _ := tls13.NewServerHandshake(tls13.TLS_AES_128_GCM_SHA256)

client.SetSharedSecret(dheSharedSecret)
server.SetSharedSecret(dheSharedSecret)

client.WriteHandshake(clientHello1)
server.ReadHandshake(clientHello1)

// 触发 HRR 时，双方 transcript 会自动折叠 ClientHello1。
server.WriteHandshake(helloRetryRequest)
client.ReadHandshake(helloRetryRequest)
client.WriteHandshake(clientHello2)
server.ReadHandshake(clientHello2)

server.WriteHandshake(serverHello)
client.ReadHandshake(serverHello)
// ...EncryptedExtensions/Certificate/CertificateVerify...

serverFinished, _ := server.BuildFinished()
client.ReadHandshake(serverFinished)

clientFinished, _ := client.BuildFinished()
server.ReadHandshake(clientFinished)
```

兼容模式的 `ChangeCipherSpec` 使用 `HandleCompatibilityCCS`：握手期间忽略，握手完成后返回 `ErrChangeCipherSpec`。

## KeyUpdate

```go
updateRecord, _ := clientLayer.SendKeyUpdate(tls13.UpdateRequested)

_, updateMessage, _ := serverLayer.Open(updateRecord)
responseRecord, _ := serverLayer.HandleKeyUpdate(updateMessage)

_, responseMessage, _ := clientLayer.Open(responseRecord)
clientLayer.HandleKeyUpdate(responseMessage)
```

- 收到对端 `KeyUpdate` 后，读方向立即推进代际并清零读序列号。
- `update_requested` 会在旧写密钥下生成 `update_not_requested` 应答，随后推进写代际并清零写序列号。
- 返回的应答记录必须在本端后续应用记录之前写出。
- 读写方向各自持有密钥、序列号和代际，互不影响；同一方向的加解密与轮换由互斥锁串行化。

## 验证

```sh
go test ./...
go test -race ./...
go vet ./...
```

测试包含：

- RFC 8448 的 X25519 共享密钥、Early/Handshake/Master Secret、双向握手流量密钥、记录 key/IV、`finished_key`、应用流量密钥与 `traffic upd` 期望值。
- HRR Transcript `message_hash` 折叠及二次 HRR 拒绝。
- 填充恢复、全零明文、超长明文/密文、篡改标签、序列号 `2^64-1`。
- 标准 1-RTT、HRR 重试、CCS 兼容处理、错误顺序与错误 Finished。
- 多轮双向 `update_requested`/`update_not_requested` 后继续收发应用数据。

## 范围说明

本包是 TLS 1.3 传输层基础组件，不是完整 `net.Conn` 实现。它不解析 X.509、不验证证书签名、不执行密钥协商或 Hello 扩展协商；这些安全边界必须由调用方的证书/身份策略和密钥交换实现提供。
