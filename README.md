# HDCP 2.3 AKE/LC/SKE 与 SRM 引擎

纯 C++17 标准库实现的可嵌入 HDCP 2.3 认证与 SRM 引擎。包含大端消息编解码、自实现
SHA-256/HMAC-SHA256/AES-128-CTR、HDCP 风格 `dkey0/dkey1/dkey2 -> kd` 派生、严格单向
握手状态机、20 ms LC 窗口、1024 次失败熔断，以及带验签和版本防回滚的多代 VRL/SRM
吊销存储。非对称证书与 SRM 签名验证通过依赖回调注入，仓库不绑定特定 RSA/PKCS 实现。

## 目录

- `include/hdcp23/`：公共 API 与协议结构。
- `src/hdcp23/`：密码原语、编解码、KDF、SRM 存储和握手状态机。
- `tests/`：无外部依赖的注册式单元测试与完整握手夹具。
- `build.sh`：配置、构建并运行 CTest。
- `CMakeLists.txt`：静态库 `hdcp23` 与测试可执行文件 `hdcp23_tests`。

## 构建与测试

```bash
./build.sh
```

也可以手动执行：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/hdcp23_tests
```

测试共 25 个用例，使用已知答案向量验证 SHA-256、HMAC-SHA256、AES-128 ECB、
AES-128-CTR，以及独立密码库计算的 HDCP `dkey/H'/L'/E_ks` 向量，并覆盖：

- 完整 `AKE -> LC -> SKE -> AUTHENTICATED` 闭环及接收端密钥解包一致性。
- `AKE_Stored_km` 配对记录路径。
- `TxCaps`/`RxCaps` 篡改导致 `H'` 常量时间校验失败。
- LC 恰好 20 ms 成功、21 ms 超时中止。
- LC 累计 1024 次失败后熔断，`reset()` 不能绕过开路状态。
- 签名错误、版本相等/回滚、错误 `SRM_ID` 和畸形 SRM。
- 已吊销 `ReceiverID` 在证书阶段被拒绝，且不产生 KM/SKE 输出。
- 消息截断、尾部字节和全部命名消息的大端往返。

## 协议字段编码

所有多字节整数均为大端序。定长字段长度严格固定；证书和非对称密文等可变字段使用长度前缀。

| 消息 | 编码 |
| --- | --- |
| `AKE_Init` | `r_tx:u64be || TxCaps[3]`，共 11 字节 |
| `AKE_Send_Cert` | `ReceiverID[5] || cert_len:u16be || DeviceCertificate || r_rx:u64be || RxCaps[3]` |
| `DeviceCertificate` | `tbs_len:u16be || tbs || sig_len:u16be || signature` |
| `AKE_No_Stored_km` | `encrypted_km_len:u32be || encrypted_km` |
| `AKE_Stored_km` | `E_kh(km)[16] || m[16]`，共 32 字节 |
| `AKE_Send_H_prime` | `H'[32]` |
| `LC_Init` | `r_n:u64be` |
| `LC_Send_L_prime` | `L'[32]` |
| `SKE_Send_Eks` | `E_ks[16] || r_iv:u64be`，共 24 字节 |

SRM v2 引擎编码以 `SRM_ID=0x91` 开头：

```text
0x91
SRM_Version:u16be
VRL_count:u16be
repeat VRL:
  generation:u16be
  receiver_count:u16be
  ReceiverID[5] * receiver_count
signature_length:u16be
signature
```

签名回调接收的是不包含 `signature_length/signature` 的规范化 `signed_body()`。接入真实
HDCP 栈时，应把回调实现为 DCP 公钥下的 RSASSA-PKCS#1 v1.5 或规范要求的其他非对称验签；
`KmEncryptor` 则接入接收端证书公钥对应的 RSAES-OAEP 加密。

## 密码与派生

SHA-256 和 HMAC-SHA256 为标准 FIPS 实现；AES-128 包含密钥扩展、块加密和大端计数器
递增的 CTR 模式。HDCP 派生块按公开 HDCP 2.x 公式实现：

```text
K'     = km XOR (0^64 || r_n)
C(ctr) = r_tx || (r_rx 末字节 XOR ctr)
dkey_ctr = AES-128(K', C(ctr))
kd     = dkey0(ctr=0) || dkey1(ctr=1)
dkey2 = dkey(ctr=2, r_n=LC_Init.r_n)
H'     = HMAC-SHA256(kd, r_tx || r_rx || TxCaps || RxCaps)
L'     = HMAC-SHA256(kd, r_n)
E_ks   = ks XOR (dkey2 XOR (0^64 || r_rx))
```

`H'`、`L'` 和 SRM/证书签名摘要比较均使用常量时间比较。该任务契约要求 `H'` 显式绑定
`r_tx/r_rx/TxCaps/RxCaps`；若对接特定 HDCP mapping 的版本描述符变体，可在调用
`compute_h_prime` 前按映射规范调整规范化消息，但状态机仍只比较双方使用同一规范生成的值。

## 控制器调用示例

```cpp
hdcp23::MockClock clock;
hdcp23::SrmStore srm_store([](const auto& body, const auto& sig) {
    return verify_dcp_srm_signature(body, sig);  // 注入非对称验签
});
hdcp23::HandshakeEngine engine(
    [](const hdcp23::ReceiverId& id, const hdcp23::DeviceCertificate& cert) {
        return verify_receiver_certificate(id, cert);
    },
    srm_store, &clock);

hdcp23::AkeInit init;
auto status = engine.start_ake(init);

hdcp23::AkeSendCert cert = receive_ake_send_cert();
hdcp23::AkeNoStoredKm km_message;
status = engine.process_cert_no_stored(
    cert,
    [&](const hdcp23::Key128& km, const hdcp23::ReceiverId&,
        const hdcp23::DeviceCertificate&) {
        return rsa_oaep_encrypt_with_receiver_key(km, cert.certificate);
    },
    km_message);

engine.process_h_prime(receive_h_prime());

hdcp23::LcInit lc_init;
engine.start_lc(lc_init);
clock.advance(5);  // 或由真实单调时钟注入毫秒时间
engine.process_l_prime(receive_l_prime());

hdcp23::SkeSendEks ske;
engine.build_ske(ske);
engine.complete_authentication();

hdcp23::SessionKeys keys;
engine.export_session_keys(keys);  // 仅 AUTHENTICATED 后成功
```

SRM 更新：

```cpp
if (!srm_store.ingest(received_srm_bytes)) {
    // 验签失败、版本回滚或格式错误：不得替换当前吊销表和版本。
}
```

## 安全语义

- 状态只能按 `Idle -> AKE_InitSent -> KmMessageSent -> AkeComplete -> LcInitSent ->
  LcVerified -> SkeSent -> Authenticated` 推进；失败进入 `Failed`，必须 `reset()`。
- LC 时间戳差值大于 20 ms 即超时；`L'` 不匹配或超时都计入同一熔断计数器。累计到
  1024 次后电路开路，后续 `start_ake` 被拒绝；`reset()` 只清零会话密钥和握手状态，
  不清除熔断计数，只有显式 `reset_circuit_breaker()` 可恢复。
- SRM 必须先通过注入验签，再检查 `SRM_Version` 严格递增；新版本中的 VRL ID 与历史
  吊销 ID 合并，已吊销 ID 不会因后续消息省略而恢复。
- 握手失败、析构和 `reset()` 使用易失写入清零 `km`、`kd`、`ks` 等敏感字节；
  `ks/r_iv` 仅在 SKE 构造并提交 `Authenticated` 后通过 `export_session_keys()` 导出。

## 嵌入说明

库只依赖 C++17 标准库，默认随机源使用 `std::random_device` 与 `std::mt19937_64`；
生产设备应注入符合 NIST SP 800-90A 或平台 TRNG 的 `RandomSource`。时钟、证书验签、
SRM 验签和 KM 非对称封装均为注入点，可替换为硬件安全模块或厂商密码库。
