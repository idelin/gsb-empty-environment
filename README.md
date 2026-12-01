# OpenPGP 二进制消息与公钥块核验包

纯 Go 标准库实现，无第三方 OpenPGP 依赖。模块根包为 `openpgp`，直接解析原始
Packet 流，面向机密邮件网关与制品验签服务。

## 安全边界

- 解析新旧两种 Packet 头、1/2/5 字节长度和 Partial Body Length 拼接；所有包均有
  大小、数量、解压深度与解压膨胀上限，截断包返回 `ErrTruncated`。
- 默认拒绝无 MDC 的 `Tag 9`。即使以 `WithInsecureTag9Parsing` 做取证解析，
  `DecryptSEIPD` 仍拒绝且不提供解密接口。
- `SEIPD` 只接受版本 `1`。只有完整 22 字节 MDC 尾部存在、前缀检查通过且
  `SHA1(prefix || plaintext || 0xD3 0x14)` 常量时间匹配后，才返回明文。
- 签名信任字段只从 Hashed Subpackets 取值。Unhashed 区出现创建/过期时间、
  Key Flags、Issuer Fingerprint、撤销原因、Primary User ID 或 Embedded Signature
  时，`TrustValid` 与绑定校验均拒绝。
- 带签发位（`0x02`）的子密钥必须携带可验证的 Embedded Signature（签名类型
  `0x19`），并使用子密钥公钥验证主密钥/子密钥绑定数据，阻断公钥拼接冒充。

## 使用示例

```go
packets, err := openpgp.ParsePackets(rawMessage)
if err != nil {
    return err
}

inner, err := openpgp.DecryptAndParseSEIPD(
    packets[0],
    blockCipher, // 由调用方按会话密钥选择的 AES/3DES block cipher
)
if err != nil {
    return err // Tag 9、缺失/伪造 MDC、超限压缩等都会在此失败
}
```

```go
err := openpgp.ValidateSubkeyBinding(primaryPacket, subkeyPacket, bindingPacket)
if err != nil {
    return err
}

sig, err := openpgp.ParseSignaturePacket(signaturePacket)
if err != nil {
    return err
}
if err := sig.TrustValid(); err != nil {
    return err
}
```

`ParseKeyring` 可按顺序分组二进制公钥块，`Keyring.Validate` 验证其中每个子密钥的
绑定关系。包内主要 API 均为可导入的服务层入口，错误可用 `errors.Is` 判断。

## 验证

```sh
go test ./...
go test -race ./...
go vet ./...
```
