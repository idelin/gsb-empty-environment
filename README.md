# EAP-GPSK C++17 静态库

无外部依赖、面向嵌入式网关的 RFC 5433 EAP-GPSK 实现。库提供：

- 自实现 AES-128 加解密、AES-CMAC-128、RFC 5433 GKDF-128。
- GPSK-1 至 GPSK-4 的大端二进制编解码，套件为 `Vendor(4) || Specifier(2)` 六字节格式。
- 完整四步双向认证状态机、Ciphersuite 策略校验、恒定时间 MAC 校验。
- MK、SK、PK、MSK、EMSK 派生；失败路径立即清空并终止会话。
- `PD_Payload_Block` 长度前缀与可选载荷透传；载荷字节参与 MAC 覆盖。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

测试覆盖 AES-128 FIPS-197 向量、AES-CMAC-128 RFC 4493 四组向量、GKDF 计数器构造、报文布局、完整握手、套件列表降级、策略拒绝、GPSK-2/3/4 MAC 篡改、随机数反射、身份/Nonce 不匹配、空身份、越界载荷和跨阶段重放。

## 头文件

- `include/gpsk/crypto.h`：AES、CMAC、GKDF、恒定时间比较和密钥清零。
- `include/gpsk/gpsk.h`：报文结构、编解码、密钥派生、`ServerSession`、`ClientSession`。

## 使用方式

```cpp
#include "gpsk/gpsk.h"

gpsk::SessionConfig server_cfg;
server_cfg.psk = psk;                       // Ciphersuite 1 至少 16 字节
server_cfg.identity = gpsk::Bytes{'g', 'a', 't', 'e', 'w', 'a', 'y'};
server_cfg.allowed_suites = {gpsk::kAesCmac128};
server_cfg.offered_suites = {gpsk::kAesCmac128};

gpsk::SessionConfig client_cfg;
client_cfg.psk = psk;
client_cfg.identity = gpsk::Bytes{'s', 'e', 'n', 's', 'o', 'r'};
client_cfg.allowed_suites = {gpsk::kAesCmac128};

gpsk::ServerSession server(server_cfg);
gpsk::ClientSession client(client_cfg);

auto g1 = server.start();
auto g2 = client.handle_gpsk1(g1.value);
auto g3 = server.handle_gpsk2(g2.value);
auto g4 = client.handle_gpsk3(g3.value);
auto ok = server.handle_gpsk4(g4.value);
if (ok && server.completed() && client.completed()) {
    // server.keys().msk / emsk / mk / sk / pk 与 client 一致
}
```

`start()/handle_*()` 接收和返回的都是以 Opcode 开头的 GPSK 载荷。嵌入 EAP 时，外层按 RFC 3748 封装为 EAP Type 51（`kEapTypeGpsk`）。

生产环境应通过 `SessionConfig::random` 注入系统 CSPRNG；未注入时使用 `std::random_device`。

## 关键校验

- GPSK-2 回显的 `CSuite_List` 必须与 GPSK-1 逐项、逐字节一致。
- `CSuite_Sel` 必须同时出现在服务端报价列表和策略白名单中，且实现必须支持。
- GPSK-2 必须回显服务端 `RAND_Server`；客户端 `RAND_Client` 不得与服务端随机数相同。
- 所有 MAC 都由解码器保留的原始覆盖区间计算，使用全字节累积 XOR 的恒定时间比较。
- GPSK-2 MAC 覆盖 `ID_Client...PD_Payload_1`，GPSK-3 覆盖 `RAND_Client...PD_Payload_2`，GPSK-4 覆盖载荷长度字段与 `PD_Payload_3`。
- 空身份、长度字段越界、非 6 倍数套件列表、额外尾随字节、状态顺序错误均立即失败。
- 失败或重放会使状态进入 `Failed`，`keys()` 中的所有密钥被清零。
