# SPNEGO C++17 安全协商库

纯 C++17 标准库实现的 RFC 4178 SPNEGO 二进制令牌解析、严格 DER 编解码与协商状态机。底层 Kerberos/NTLM/私有机制的令牌处理、`GetMIC` 和 `VerifyMIC` 全部通过调用方注入的回调完成；库本身不链接 OpenSSL、GSS-API 或任何第三方依赖。

## 目录

- `include/spnego/spnego.hpp`：公共 API、错误码、诊断结构与状态机声明。
- `src/spnego_der.cpp`：严格 DER 游标、OID 规范化、GSS-API/SPNEGO 编解码与解析。
- `src/spnego_state.cpp`：`SpnegoAcceptor` 与 `SpnegoInitiator` 状态迁移和安全门禁。
- `tests/test_spnego.cpp`：零第三方依赖对抗测试套件。
- `CMakeLists.txt`：静态库、测试与 CTest 配置。

## 构建与测试

要求 CMake 3.16+ 和支持 C++17 的编译器。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j2
ctest --test-dir build --output-on-failure
```

只构建库：

```bash
cmake --build build --target spnego -j2
```

使用方通过 CMake 目标链接：

```cmake
add_subdirectory(path/to/spnego)
target_link_libraries(your_gateway PRIVATE spnego)
```

或安装后使用 `spnego` 静态库与 `include/spnego/spnego.hpp`。

## 报文约束

客户端首包必须是：

```text
APPLICATION 0 [0x60]
  OID 1.3.6.1.5.5.2                 # SPNEGO
  [0] NegTokenInit
    SEQUENCE {
      [0] mechTypes SEQUENCE OF OID # 必需、非空、无重复
      [1] reqFlags BIT STRING       # 可选
      [2] mechToken OCTET STRING    # 可选
      [3] mechListMIC OCTET STRING  # 可选
    }
```

后续报文为顶层 `[1] NegTokenResp`：

```text
[1] NegTokenResp
  SEQUENCE {
    [0] negState ENUMERATED          # 0 completed / 1 incomplete / 2 reject / 3 request-mic
    [1] supportedMech OID            # 首个目标响应必需
    [2] responseToken OCTET STRING
    [3] mechListMIC OCTET STRING
  }
```

解析器拒绝不定长长度、非最短长度、OID 子标识符非规范前导 `0x80`、截断、尾部残留、非最短 OID、重复 OID、重复或乱序上下文显式标签，以及不符合 schema 的内层标签。

## 安全字节绑定

`mechListMIC` 的唯一消息输入是客户端 `NegTokenInit.mechTypes` 中 `MechTypeList` 的完整 DER `SEQUENCE` TLV（包含 `30` tag 与长度），不是外层 `[0]` 包装，也不是重新序列化或策略过滤后的列表。

- `SpnegoAcceptor` 保存线上收到的精确 `mechTypes` TLV，并将同一 `Bytes` 传给 `VerifyMIC`。
- `SpnegoInitiator::start()` 只编码一次提议列表，`originalMechTypesDer()` 返回该字节；`GetMIC` 始终使用同一缓冲区。
- 状态机不会根据服务端选择结果重建或过滤该字节。

## Optimistic Token 隔离

`NegTokenInit[2] mechToken` 只允许按客户端列表第一项机制处理。若 `NegotiationPolicy` 选择的 OID 不是 `offered_mechanisms.front()`，Acceptor 会：

1. 记录 `optimistic_token_ignored = true`；
2. 不把该令牌传给任何选中机制的 `ProcessToken` 回调；
3. 返回 `accept-incomplete` 和 `supportedMech`，由 Initiator 为新选择机制启动独立令牌交换。

## MIC 完成门禁

默认策略启用严格门禁。除“客户端只提议一个机制、选中该项且没有额外机制往返”的 RFC 单机制一轮例外外，当以下任一条件成立时，完成前必须验证 `mechListMIC`：

- 选中机制 `MechanismHandlers.supports_mic == true`；
- 服务端选择的不是客户端首选 OID。

缺少 MIC、`VerifyMIC` 失败、跨报文重复且矛盾的 `supportedMech`，或状态冲突都会使对应状态机进入终态失败，并返回：

```cpp
SpnegoStatus::DowngradeOrMicFailure
```

具体原因在 `SpnegoResult::diagnostics.error.code` 中，例如 `MissingMechListMic`、`MicVerificationFailed` 或 `ContradictorySupportedMech`。

## 回调接口

```cpp
using namespace spnego;

MechanismRegistry registry;

MechanismBinding kerberos;
kerberos.oid = makeOid(kKerberosV5OidDotted);
kerberos.display_name = "Kerberos V5";
kerberos.handlers.supports_mic = true;

kerberos.handlers.process_token =
    [&krb_context](const Bytes& token) -> MechanismTokenResult {
        Bytes output;
        if (!krb_context.accept(token, output)) {
            return {MechanismStep::Failed, {}, krb_context.last_error()};
        }
        return {krb_context.needs_more() ? MechanismStep::Continue
                                         : MechanismStep::Complete,
                std::move(output), {}};
    };

kerberos.handlers.get_mic =
    [&krb_context](const Bytes& message) -> MechanismMicResult {
        Bytes mic;
        if (!krb_context.get_mic(message, mic)) {
            return {false, {}, krb_context.last_error()};
        }
        return {true, std::move(mic), {}};
    };

kerberos.handlers.verify_mic =
    [&krb_context](const Bytes& message, const Bytes& mic) -> MechanismVerifyResult {
        return krb_context.verify_mic(message, mic)
                   ? MechanismVerifyResult{true, {}}
                   : MechanismVerifyResult{false, "MIC mismatch"};
    };

registry.registerMechanism(std::move(kerberos));

NegotiationPolicy policy;
policy.acceptor_preferences = {makeOid(kKerberosV5OidDotted)};

SpnegoAcceptor acceptor(policy, registry);
SpnegoResult incoming = acceptor.process(negotiation_token);

if (incoming.status == SpnegoStatus::NeedMore) {
    gateway_send(incoming.token);
} else if (incoming.status == SpnegoStatus::Completed) {
    // incoming.token 是发送给对端的 accept-completed 报文；会话可交付。
} else if (incoming.status == SpnegoStatus::DowngradeOrMicFailure) {
    gateway_terminate(incoming.diagnostics.error);
}
```

发起方：

```cpp
InitiatorConfig config;
config.offered_mechanisms = {
    makeOid(kKerberosV5OidDotted),
    makeOid(kNtlmSspOidDotted),
};

SpnegoInitiator initiator(config, registry);
SpnegoResult first = initiator.start();
gateway_send(first.token);

SpnegoResult reply = initiator.process(server_token);
while (reply.status == SpnegoStatus::NeedMore) {
    gateway_send(reply.token);
    reply = initiator.process(gateway_receive());
}
if (reply.status == SpnegoStatus::Completed) {
    // 协商完成。
}
```

回调捕获的底层机制上下文必须比 `MechanismRegistry`、`SpnegoAcceptor` 和 `SpnegoInitiator` 存活更久；库只保存 `std::function` 回调，不拥有具体机制凭据或安全上下文。

## 诊断结构

`NegotiationDiagnostics` 提供：

- `events`：状态迁移与安全决策轨迹；
- `error`：阶段、错误码、消息和 DER 偏移；
- `offered_mechs`、`selected_mech`；
- `optimistic_token_present`、`optimistic_token_ignored`；
- `mic_required`、`mic_generated`、`mic_verified`；
- `response_rounds`、`completed`。

`SpnegoParseError` 也携带 `SpnegoErrorCode` 与字节偏移；`tryParseSpnegoToken()` 提供不抛异常的解析入口。

## 测试覆盖

`spnego_tests` 使用内置确定性伪 MIC 与脚本化机制回调，不依赖网络或系统 GSS：

- DER/OID/报文编解码往返；
- 双机制正常多轮协商与 `mechListMIC` 验证；
- 首选机制被策略回退到第二机制后的重新交换；
- MITM 删除强 OID 后，客户端 MIC 基于原始列表而服务端基于篡改列表，验证失败并标记 `DowngradeOrMicFailure`；
- 剥离最终 `mechListMIC` 后在完成门禁终止；
- `optimistic` 令牌与非首选机制错配时不进入错误回调；
- 发起方/接受方两侧重复矛盾 `supportedMech`；
- 单一机制一轮完成时允许 RFC 例外省略 MIC；
- 不定长、非最短长度、前导 `0x80` OID、重复上下文标签、乱序标签、重复 OID、截断和尾部残留。

使用 sanitizer 验证：

```bash
cmake -S . -B build-san \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer -g' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'
cmake --build build-san -j2
ctest --test-dir build-san --output-on-failure
```
