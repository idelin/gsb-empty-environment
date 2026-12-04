# gs2_sasl — 嵌入式 GS2/SASL 服务端认证组件

无外部依赖的 C++17 静态库，按 [RFC 5801](https://www.rfc-editor.org/rfc/rfc5801)
实现服务端 SASL GS2 帧解析、GSS-API `InitialContextToken` 的 DER 解析，以及通道
绑定（channel binding）策略校验。仅使用 C++17 标准库。

## 功能

- **GS2 帧头解析**（`include/gs2/gs2_header.hpp`）
  - 可选非标准帧标志 `F,`
  - 通道绑定标志 `n,` / `y,` / `p=<cb-name>,`
  - 可选授权身份 `a=<authzid>`
  - authzid 精确逆转义：仅接受 `=2C`（`,`）与 `=3D`（`=`）
  - 拒绝裸逗号、裸等号、非法十六进制转义、空 authzid、空 `p=` 名称等
- **DER / OID 解析**（`include/gs2/der.hpp`、`include/gs2/oid.hpp`）
  - 严格 DER TLV：拒绝不定长、非最小长度编码、高号标签、尾随字节
  - OID 点分串 ↔ DER 内容互转，base-128 非最小编码拒收
- **GSS-API InitialContextToken**（`include/gs2/gss_token.hpp`）
  - 提取机制 OID 并与协商的 SASL 机制名一致性校验
- **机制注册表**（`include/gs2/mechanism_registry.hpp`）
  - 内置 `GS2-KRB5`（1.2.840.113554.1.2.2）、`GSS-SPNEGO`（1.3.6.1.5.5.2）、
    `SCRAM-SHA-1`（1.3.6.1.5.5.14）、`SCRAM-SHA-256`（1.3.6.1.5.5.18）
  - `-PLUS` 变体透明归一到同一 GSS-API OID；支持自定义注册
- **策略引擎**（`include/gs2/gs2_policy.hpp`）
  - 阻断 `y,` 降级攻击（服务端支持通道绑定时）
  - 阻断 `p=` 绑定类型 / 数据不匹配
  - 组装应用数据输入：原始 gs2-header 字节 + TLS 通道绑定字节
  - authzid 授权回调；缺省 fail-closed 拒绝一切授权身份

## 目录结构

```
include/gs2/   公共头文件
src/           库实现
tests/         轻量单元测试（无第三方框架）
CMakeLists.txt 构建与 ctest 入口
```

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
(cd build && ctest --output-on-failure)
```

若环境中 `ar`/`ranlib` 不在默认路径，可显式指定：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/path/to/ar -DCMAKE_RANLIB=/path/to/ranlib
```

产物为静态库 `libgs2_sasl.a` 与测试程序 `gs2_tests`（60 个用例）。

## 使用示例

```cpp
#include "gs2/gs2_policy.hpp"

gs2::Gs2ServerConfig config;
config.saslMechanism = "SCRAM-SHA-256-PLUS";
config.serverSupportsChannelBinding = true;
config.channelBindingName = "tls-server-end-point";
config.channelBindingData = tlsCbBytes;                 // 底层 TLS 绑定字节
config.authorize = [](std::string_view authzid,
                      std::string_view) { return authzid == "alice"; };

gs2::Gs2Verification result;
gs2::Gs2Error error = gs2::verifyInitialMessage(config, firstMessage, result);
if (error != gs2::Gs2Error::Ok) {
    // 拒绝登录，gs2::toString(error) 给出原因
}
// result.channelBindingInput == gs2-header 原始字节 + tlsCbBytes
```

## 测试覆盖

- 正常绑定：`p=` 名称匹配、通道绑定输入拼接、`-PLUS` OID 归一
- 降级拦截：服务端支持 CB 时 `y,` 返回 `DowngradeAttempt`
- 绑定不匹配：`p=` 名称错误、服务端不支持 CB、强制 CB 策略
- 畸形拒收：裸逗号 / 裸等号 / 非法转义 / 空值、DER 截断与非最小长度
- authzid 注入：fail-closed 与授权回调拒绝越权身份
