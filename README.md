# MLE Guard — C++17 MLE 入站帧核验库

`mle_guard` 是一个零第三方依赖的 C++17 静态库，用于边界路由器/Thread 1.3
Mesh 协议栈对入站 MLE 帧执行：

- 安全套件标志与明文引导消息白名单校验；
- IEEE 802.15.4 风格 Auxiliary Security Header 解码；
- 13 字节 CCM* Nonce 构造与调用方注入的 AES-128-CCM* 回调；
- 常规/`0xFF` 扩展 TLV 解析、越界截断与关键 TLV 重复检查；
- Challenge/Response 与源 EUI-64 绑定、未决 Challenge 和 Link Accept 仲裁；
- 邻居 `(KeySequence, FrameCounter)` 防重放、饱和计数拒绝和密钥轮换原子切换。

库本身不绑定具体 AES 实现：平台提供 AES-128-CCM* 回调，库负责线格式、状态
机和“验签通过后才提交状态”的顺序。

## 帧格式

默认线格式在 MLE TLV 前保留一个 MLE Command 字节：

```text
安全模式 0x00:
  Suite(1) = 0x00
  Auxiliary Security Header(10)
  CCM* ciphertext = MLE Command(1) + TLV sequence
  MIC(4)，Security Level 5 = ENC-MIC-32

明文模式 0xFF:
  Suite(1) = 0xFF
  MLE Command(1)
  TLV sequence
```

Auxiliary Security Header 固定为 Key ID Mode 2、Security Level 5：

```text
偏移 0     Security Control = 0x15
偏移 1..4  FrameCounter，小端
偏移 5..8  KeySource，大端；本库将其作为当前 Key Sequence
偏移 9     KeyIndex
```

CCM* Nonce 按 IEEE 802.15.4 非 TSCH 布局构造：

```text
EUI-64 Source Address(8) || FrameCounter(4, little-endian) || Security Level(1 = 0x05)
```

传给 CCM* 回调的 AAD 是加密前的 `Suite + Auxiliary Security Header`
（共 11 字节）。回调接收独立的 `ciphertext` 与 4 字节 `mic`，并根据
`CcmRequest::security.key_source` / `key_index` 选择或派生对应密钥。

TLV 长度编码：

- 普通形式：`Type(1) + Length(1) + Value(Length)`，长度 `0..254`；
- 扩展形式：`Type(1) + 0xFF(1) + LengthBE(2) + Value(Length)`；
- 任何头部或 Value 超出帧边界都会返回具体截断错误；
- 默认禁止重复的 `Source Address(0)`、`Mode(1)`、`Challenge(3)`、
  `Response(4)`、`MleFrameCounter(8)`、`Leader Data(11)`。

若协议栈使用“TLV-only”负载，可设置
`MleGuardConfig::command_prefix = false`，并通过 `FrameInput::command_hint`
传入 MLE 命令。

## 安全仲裁顺序

`MleGuard::verify()` 只在所有检查通过后提交邻居和 Challenge 状态：

1. 校验 Suite 标志；`0xFF` 仅允许配置的引导命令，默认仅 `LinkRequest(0)`。
2. 解码并强制 `Security Control == 0x15`，检查 Aux 头和 MIC 边界。
3. 构造 Nonce/AAD，调用注入的 AES-128-CCM* 回调；回调失败即返回
   `CcmAuthenticationFailed`，不更新任何密钥序列或计数器。
4. 解密后解析 Command 与 TLV，检查截断、扩展长度、重复关键 TLV 和固定值长度。
5. 校验 Source Address TLV 与帧源 EUI-64 一致。
6. Response 必须与同一 EUI-64、未过期且字节相同的 Challenge 匹配；
   `LinkAccept` 在没有 Response 时也必须存在有效未决 Challenge。
7. 对加密帧执行邻居状态仲裁：
   - 更低 `KeySequence`：`StaleKeySequence`，旧序列帧不能覆盖新状态；
   - 同序列：计数器必须严格递增，`0xFFFFFFFF` 一律按饱和值拒绝；
   - 更高序列：只有 CCM* 回调已用该 Key Source 对应新密钥验签成功，
     才原子写入新 `KeySequence` 和该帧计数器基线。
8. 全部通过后更新邻居表，并消费匹配 Challenge、登记本帧新 Challenge。

这保证未验签的高序列探测不会造成序列跃迁，也保证失败帧不会推进防重放基线。

## 快速集成

```cpp
#include "mle_guard/mle_guard.hpp"

using namespace mle_guard;

static bool platformAes128CcmStar(const CcmRequest& request, Bytes& plaintext) {
    // 1. Use request.source_address, request.security.key_source and
    //    request.security.key_index to obtain/derive the AES-128 key.
    // 2. Run AES-128-CCM* with request.nonce (13 bytes),
    //    request.aad, request.ciphertext and request.mic (4 bytes).
    // 3. Return false on MIC mismatch or key selection failure; otherwise
    //    write the decrypted command+TLV payload into plaintext.
    return true;
}

int handleInboundMle(const uint8_t* frame, size_t frame_len,
                     const Eui64& source_eui64, uint64_t now_ms) {
    static MleGuard guard;  // 生产环境可由协议栈对象持有。

    FrameInput input;
    input.frame = ByteView(frame, frame_len);
    input.source_eui64 = source_eui64;
    input.now_ms = now_ms;
    input.ccm = platformAes128CcmStar;

    VerificationResult result = guard.verify(input);
    if (!result.accepted) {
        // result.reason / result.detail 可用于计数、日志和链路拒绝。
        return static_cast<int>(result.reason);
    }

    // result.command、result.tlvs、result.challenge、result.response、
    // result.leader_data 等供后续 MLE 状态机使用。
    return 0;
}
```

协议栈主动发出 Challenge 时，可调用：

```cpp
guard.registerOutboundChallenge(peer_eui64, challenge, now_ms, 30000);
```

随后收到来自同一 peer 的 Response TLV 时即可完成绑定核验。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接编译零框架测试：

```bash
clang++ -std=c++17 -Iinclude -Wall -Wextra -Wpedantic \
  tests/test_mle_guard.cpp src/mle_guard.cpp -o mle_guard_tests
./mle_guard_tests
```

测试覆盖：

- TLV 常规长度、`0xFF` 两字节大端扩展长度和所有截断路径；
- 明文 `0xFF` 仅允许配置的引导命令，未知 Suite 拒绝；
- Aux 控制字节、字段端序、13 字节 Nonce 和 MIC 失败；
- 合法 Key Sequence 轮换及新序列计数器基线；
- 轮换后旧 Key Sequence/旧帧重放拒绝；
- `0xFFFFFFFE -> 0x00000000` 回绕和 `0xFFFFFFFF` 饱和拒绝；
- 伪造更高 Key Sequence 但 CCM* 验签失败时状态不变；
- 未配对 Response、跨 EUI-64 Response、过期 Challenge 和孤立 Link Accept；
- Challenge/Response 端到端绑定及关键 TLV 重复拒绝。

## 目录

- `include/mle_guard/mle_guard.hpp`：公开 API、线格式常量和状态类型；
- `src/mle_guard.cpp`：解析、TLV、Challenge 注册表和仲裁实现；
- `tests/test_mle_guard.cpp`：无第三方测试框架的场景测试；
- `CMakeLists.txt`：静态库、测试可执行文件和 `ctest` 配置。
