# u2fverify — 纯 C++17 FIDO U2F (CTAP1) 核验核心

面向企业硬件安全密钥认证服务与零信任代理的可嵌入核验库：直接解析 FIDO U2F
（CTAP1）原始 ISO 7816-4 扩展 APDU 注册/认证响应二进制帧，内置纯 C++17
SHA-256，零外部依赖；ECDSA P-256 验签通过回调注入（可对接硬件安全模块、
OpenSSL 或任意已审计的 P-256 实现）。

编译契约：`-std=c++17 -Wall -Wextra -Wconversion -Werror`（CMake 目标
`u2f_warnings` 对库与测试同时生效）。

## 安全防线

- **严格帧解析**：注册帧固定首字节 `0x05`、65 字节未压缩 P-256 公钥且首字节
  必须为 `0x04`、1 字节 `keyHandleLen` + 变长 `keyHandle`；手写最小 DER
  TLV 定界器精确切分 X.509 Attestation 证书与 DER ECDSA 签名；尾部必须
  恰好为状态字 `0x9000`，截断、尾部多余字节、非最小 DER 长度/整数一律拒绝。
- **规范待签消息**：
  - 注册：`0x00 || SHA256(appId) || SHA256(clientData) || keyHandle || userPublicKey`
  - 认证：`SHA256(appId) || userPresence || counter(4 BE) || SHA256(clientData)`
- **User Presence**：认证帧 `userPresence` 必须 `bit0 == 1` 且保留高位全零，
  阻断无物理触碰的静默签发。
- **跨站点/AppID 混淆**：最小严格 JSON 解析 `clientData`，`typ` 精确匹配
  `navigator.id.finishEnrollment`（注册）或 `navigator.id.getAssertion`
  （认证），跨流程互换直接拒绝；`challenge` 常量时间匹配服务端单次挑战；
  `origin` 与授权 FacetID 精确字符串匹配（不做后缀/域宽松匹配）。
- **重放与克隆**：认证 `counter` 必须严格大于数据库持久化 `last_counter`；
  相等（重放）或回退（克隆）返回 `CounterEqualReplay` / `CounterRollback`，
  并置 `clone_detected = true`，调用方必须告警并阻断登录，仅成功后持久化
  `next_counter`。
- **密码学边界**：库只做编码与消息重构；证书内 P-256 SPKI 由最小 X.509
  遍历提取，注册签名用证书公钥、认证签名用注册时持久化的用户公钥，均经
  回调验证。回调按 U2F 惯例对完整待签消息做 ECDSA-with-SHA-256 验签
  （测试回调即如此实现，并含一组 LibreSSL 独立 KAT 向量）。

## 目录

- `include/u2f/`：公共 API（`u2f.hpp` 总入口、`error.hpp`、`sha256.hpp`、
  `der.hpp`、`client_data.hpp`、`base64.hpp`、`bytes.hpp`、`types.hpp`）。
- `src/`：库实现（SHA-256、DER 定界/X.509 SPKI 提取、严格 JSON、Base64URL、
  注册/认证核验、共享策略）。
- `tests/`：零外部依赖测试套件；`p256_test.hpp` 为测试专用自包含 P-256
  签名/验签（仅测试使用，库本身不含曲线运算），`u2f_fixtures.hpp` 构造
  合规帧与证书。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可直接运行 `./build/tests/u2f_tests`。测试共 36 个用例，覆盖：

- SHA-256 FIPS 向量与流式分块；DER 长度定界、真实 LibreSSL 签名 r/s 解析、
  尾部/截断/非最小整数拒绝、证书 SPKI 提取、Base64URL、常量时间比较；
- clientData 正常解析、Unicode 转义/多余字段、畸形 JSON/重复键/缺字段；
- 合规注册帧端到端验签（含与 LibreSSL 交叉的 P-256 KAT）、`0x05`/`0x04`
  首字节拒绝、截断/尾部/坏状态字、`typ` 跨流程混淆、challenge/origin 不符、
  AppID 串站、签名篡改、回调缺失；
- 合规认证帧验签与 counter 推进、`userPresence=0` 拦截、保留位非零、
  counter 相等/回退克隆告警、重放序列、`typ` 混淆、challenge/origin 策略、
  跨站 AppID、异密钥拒绝、帧篡改；
- 注册→认证凭据生命周期端到端流程。

## 接入示例

```cpp
#include "u2f/u2f.hpp"

static bool my_p256_verify(const u2f::P256PublicKey& key,
                           const uint8_t* msg, std::size_t n,
                           const u2f::P256Signature& sig, void* ctx) {
    // 用你的 P-256 提供方（OpenSSL/EVP、硬件模块…）对 SHA-256(msg)
    // 验证 sig.r/s；返回 true 表示签名有效。
    return MyCrypto::ecdsa_p256_verify_sha256(key, msg, n, sig, ctx);
}

// 注册
u2f::RegistrationOptions ropt;
ropt.app_id = "https://example.com/appid";
ropt.expected_challenge = server_challenge_string; // 单次、已下发
ropt.expected_origin = "https://example.com";      // 授权 FacetID
ropt.verify = &my_p256_verify;

u2f::RegistrationResult reg =
    u2f::verify_registration(raw_apdu_response, client_data_json, ropt);
if (!reg.ok()) { /* 按 u2f::error_name(reg.error) 记录/拒绝 */ }
else {
    // 持久化 reg.key_handle 与 reg.user_public_key.bytes（65 字节）。
}

// 认证
u2f::AuthenticationOptions aopt;
aopt.app_id = "https://example.com/appid";
aopt.expected_challenge = server_challenge_string;
aopt.expected_origin = "https://example.com";
aopt.registered_public_key = &stored_public_key; // 由 keyHandle 查出
aopt.last_counter = db.last_counter_for(key_handle);
aopt.verify = &my_p256_verify;

u2f::AuthenticationResult auth =
    u2f::verify_authentication(raw_apdu_response, client_data_json, aopt);
if (auth.clone_detected) { raise_clone_alarm(key_handle); } // 必须阻断
if (auth.ok()) { db.update_counter(key_handle, auth.next_counter); }
```

## 错误码

所有拒绝路径返回 `u2f::Error` 枚举（见 `include/u2f/error.hpp`），可用
`u2f::error_name()` / `u2f::error_description()` 转日志；结果结构同时带回
解析出的公钥、keyHandle、证书、重构消息与 `clone_detected` 标志，便于
审计与指标埋点。

## 备注

- 库不做 Attestation 证书链/根证书校验（离线核验核心只精确切分并取证书内
  公钥）；证书链信任策略应由认证服务在回调之外另行实施。
- challenge 的一次性消费（签发后作废）与 counter 持久化属于服务端状态；
  库提供常量时间匹配与严格单调校验这两个硬防线原语。
