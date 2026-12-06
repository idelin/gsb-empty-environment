企业专网加密组播架构中，组密钥控制器（GCKS）通过单播拉取与组播推送向海量成员路由器（GM）下发组加密密钥。为成员端安全策略宿主开发可导入的 Go 标准库校验包，严格遵循 RFC 6407（GDOI）实现 GROUPKEY-PULL 响应与 GROUPKEY-PUSH 组播报文的线格式解析、策略准入与防重放仲裁。包需解析载荷链表结构，完整支持 SA（含 SA KEK 与 SA TEK 加密/认证属性）、KD（Key Download 密钥包）、SEQ（32 位单调推送序号）、ID（Group ID）与 SIG（ECDSA-P256 数字签名）及对称完整性保护载荷；校验 GROUPKEY-PUSH 报文须先以可信 GCKS 公钥验签并用当前有效 KEK 校验 HMAC-SHA-256/解密密钥下载载荷，仅在全部校验通过后才原子安装新的 TEK 与 SPI 条目并提交更新后的 SEQ 游标。策略校验层须强制检查 SA TEK 算法套件满足本地最低安全基线、密钥生存期非零且未过期、同一组内 SPI 无冲突覆写，按 Group ID 隔离 SEQ 防重放状态并支持组播乱序窗口配置。必须拦截过期 GROUPKEY-PUSH 重放、跨 Group ID 密钥注入、弱加密套件降级以及伪造 SIG 载荷。附带 Go 单元测试覆盖拉取/推送全流程、序号回退与降级阻断。

## 使用方式

包路径为模块根包 `formal.local/w07-199e4d8711`，包名 `gdoi`，仅依赖 Go 标准库。

```go
v, err := gdoi.NewValidator(gdoi.ValidatorConfig{
    TrustedGCKS: gcksPublicKey,
    Policy:      gdoi.DefaultPolicy(),
})
if err != nil {
    return err
}

pull, err := gdoi.ParseGroupKeyPull(pullResponse)
if err != nil {
    return err
}
if _, err := v.ProcessPull(pull); err != nil {
    return err
}

push, err := gdoi.ParseGroupKeyPush(multicastDatagram)
if err != nil {
    return err
}
_, err = v.ProcessPush(push)
```

`ProcessPush` 的顺序是：ECDSA-P256 验签、以组内当前 KEK 校验 HMAC-SHA-256 或解密 KD、策略准入、加锁复核 SEQ/SPI，最后一次性提交 TEK、SPI、KEK 与 SEQ。任何一步失败都不改变成员状态。

默认基线要求 TEK 为 AES-CBC/AES-CTR/AES-GCM-16、密钥长度至少 256 位、生命周期非零；非 AEAD 套件还要求 HMAC-SHA-256 或更强完整性算法。可通过 `Policy` 调整最低位数、允许套件、生命周期上限和 `ReplayWindow`。`ReplayWindow=0` 表示严格单调 SEQ，大于零时允许窗口内未出现过的乱序序号，重复序号仍拒绝。

已实现的线格式载荷：`SA`、`SAK`、`SAT`、`KD`、`SEQ`、`ID`、`SIG`、`HASH`，并支持可选 28 字节 ISAKMP/GDOI 头部。KD 的 AES-GCM 保护信封是本包在 RFC 6407 KD 外包一层成员侧保护的可选扩展；标准 KD 明文仍按 RFC 6407 Key Packet 结构解析，HMAC-SHA-256 则通过 `HASH` 载荷承载。
