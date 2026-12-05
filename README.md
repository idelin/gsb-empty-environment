# EAP-POTP C++17 认证状态机组件

本目录提供一个纯 C++17 标准库实现的 EAP-POTP（RFC 4793 风格）网关侧认证组件，包含内置 SHA-256/HMAC-SHA256、域分隔密钥派生、TLV 编解码、服务端状态机、客户端状态机、计数器窗口、双 OTP 再同步、失败锁定、通道绑定和 MSK/EMSK 释放边界。

## 目录

- `include/eap_potp/eap_potp.hpp`：可导入的公共 API。
- `src/eap_potp.cpp`：密码学、TLV、`TokenStore`、`GatewayServer`、`TokenPeer` 实现。
- `tests/test_eap_potp.cpp`：自包含单元测试，无第三方测试框架。
- `CMakeLists.txt`：构建静态库 `eap_potp` 和测试可执行文件。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

严格警告构建使用 `-Wall -Wextra -Wpedantic -Werror`。在当前 macOS Command Line Tools 环境中，CMake 会在 `/usr/bin/ar` 是失效的 `xcode-select` 垫片时优先使用 `/Library/Developer/CommandLineTools/usr/bin/ar`。

可选用 AddressSanitizer/UBSan 验证：

```sh
cmake -S . -B build-asan \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'
cmake --build build-asan --parallel
./build-asan/eap_potp_tests
```

## 协议状态流

1. `GatewayServer::start(user)` 发送 `Challenge`，携带 `Session-ID`、`SNonce` 和 `Iteration-Count`。
2. `TokenPeer::handle(challenge)` 生成 `PNonce`、当前 `Counter` 和 OTP，返回 `Response`。
3. 服务端检查令牌状态和计数器窗口：
   - `last_counter < c <= last_counter + W`：普通窗口认证，校验 OTP 后返回带服务端 MAC 的 `Challenge`。
   - `c > last_counter + W`：返回带 `S` 重同步标志的挑战，要求提交相邻 `(c, c+1)` 的 `OTP` 与 `Next-OTP`。
4. 客户端先校验服务端 MAC；再同步时 `MAC` 属性为两个连续 OTP 对应 MAC 的拼接，客户端逐段恒定时间校验。
5. 客户端发送最终 `Response`，包含客户端 MAC 和受 MAC 保护的 `Channel-Binding`（NAS 标识）。
6. 服务端逐段校验客户端 MAC，并用网关外层声明的 NAS 标识与通道绑定精确比较；全部通过后原子推进计数器并返回带确认 MAC 的 `Success`。
7. 客户端校验 `Success` MAC 后才得到 `SessionKeys{MSK, EMSK}`。任何中间 `ClientOutcome` 或 `ServerOutcome` 在认证完成前都不返回密钥。

## 安全不变量

- 每个用户令牌的 `TokenRecord::last_counter` 表示已消费的最高计数器；`c <= last_counter` 一律拒绝。
- 普通前瞻窗口为 `last_counter + 1 ... last_counter + lookahead_window`；成功时立即把 `last_counter` 推进到命中步长。
- 再同步必须同时校验 `c` 与 `c+1` 两个 OTP，并且两个 OTP 派生密钥对应的服务端/客户端/成功 MAC 全部通过；成功后 `last_counter = c + 1`。
- `failure_count` 达到 `lock_threshold` 后 `locked=true`，后续请求在密码学校验前直接返回 `TokenLocked`；管理方可调用 `TokenStore::unlock`。
- 所有必需属性按状态阶段校验，重复 TLV 类型被拒绝，乱序状态转移返回 `InvalidState`。
- 相同请求摘要的重传返回已缓存应答，不会重复推进计数器或重复计数。
- `TokenStore::serialize()` / `TokenStore::deserialize()` 提供二进制快照；宿主可将该字节持久化到受保护存储，从而实现跨进程重启的计数器与锁定状态。

## 集成示例

```cpp
#include "eap_potp/eap_potp.hpp"

using namespace eap_potp;

int main() {
  GatewayConfig config;
  config.lookahead_window = 4;
  config.lock_threshold = 5;

  Bytes seed = /* 由令牌发放流程安全注入的 32 字节种子 */;
  TokenStore store;
  store.provision("alice", seed, /*last_counter=*/10, config);

  GatewayServer server(store, config);
  TokenPeer peer(TokenCredential{"alice", seed, /*counter=*/12, 8},
                 "nas-primary-01", config);

  Frame challenge = server.start("alice");
  auto first = peer.handle(challenge);
  auto proof = server.handle(*first.reply, "nas-primary-01");
  auto final_proof = peer.handle(proof.frame);
  auto success = server.handle(*final_proof.reply, "nas-primary-01");
  auto keys = peer.handle(success.frame);

  if (success.authenticated && keys.authenticated) {
    // keys.keys.msk / keys.keys.emsk 仅在此处可交付给 EAP 下层。
  }
}
```

测试覆盖正常双向认证、窗口前瞻边界、同计数器/更小计数器重放拒绝、重叠会话同计数器双消费、双 OTP 再同步、连续失败锁定、通道绑定 NAS 不一致、缺失/重复属性、乱序转移、MAC 篡改、TLV 编解码和重传缓存。
