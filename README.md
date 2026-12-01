车联网（V2X）与机密边缘通信网关在解密 RFC 9052 `COSE_Encrypt0` 二进制安全载荷前，需要一套可嵌入通信核心的零外部依赖 C++17 核验库（按 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译，AEAD 加解密原语由调用方回调提供），直接解析原始确定性 CBOR 字节流并执行算法防降级、关键头校验与 Nonce 重用阻断。库须实现：1）内置严格 RFC 8949 Section 4.2 确定性 CBOR 解码器（拒绝不定长编码、非最短整型、重复 Map 键与嵌套深度超限），解析可选 Tag `16` 包裹的 3 元组 `COSE_Encrypt0 = [protected: bstr, unprotected: map, ciphertext: bstr]`，核对外部输入无尾部垃圾字节；2）解析 `protected`（若非空须为合法 CBOR Map）与 `unprotected` 头参数：强制要求密码算法参数 `alg (1)` 必须位于 `protected` 头且仅允许 AEAD 强算法白名单（如 `A256GCM (3)`、`ChaCha20/Poly1305 (24)`），阻断将 `alg` 放在 `unprotected` 头的未认证降级攻击以及同时在两侧声明冲突头键的混淆攻击；严格校验 `crit (2)` 关键扩展数组仅允许出现在 `protected` 头、不可为空，遇到任何未知关键头 ID 立即 fail-closed 拒绝；3）实现单密钥 Nonce 防重用与 `Enc_structure` AAD 精确构造：从头部提取 `IV (5)`（强制 12 字节长度，禁止缺失或截断），维护按 `(kid, alg)` 隔离的已观测 IV 集合与序号上限，拦截任意相同密钥下的重复 IV/Nonce（彻底防 AES-GCM 密钥流重用与认证密钥泄露）；按 RFC 9052 第 5.3 节严格确定性 CBOR 编码 `Enc_structure = ['Encrypt0', body_protected_bstr, external_aad_bstr]` 并连同 `ciphertext` 交给 AEAD 验签解密回调；4）单元测试覆盖合规 `COSE_Encrypt0` 与外部 AAD 验证、`alg` 置于 `unprotected` 拒绝、未知 `crit` 扩展拒绝、同密钥重复 IV 拦截、重复 Map 键与非最短 CBOR 拒绝。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标为 `cose_encrypt0`，公共头文件为 `include/cose/encrypt0.h`，只依赖 C++17 标准库。

## 嵌入式调用

调用方实现 AEAD 解密回调，并根据 `AeadDecryptRequest::key_id` 选择实际密钥。回调返回 `true` 前必须完成认证标签校验，并将明文写入 `plaintext`。

```cpp
cose::Encrypt0Verifier verifier;
cose::VerifyResult result = verifier.verify_and_decrypt(
    cose::ByteView(cose_bytes),
    cose::ByteView(external_aad),
    my_aead_decrypt,
    callback_context);
```

核验顺序为：严格 CBOR 解析、头部安全检查、`Enc_structure` 构造、Nonce 登记、AEAD 回调。Nonce 在回调前登记，因此认证失败后同一 IV 也不能重试；这与“失败即消耗”的 fail-closed 策略一致。默认单 `(kid, alg)` 上限为 `2^32 - 1` 个不同 Nonce，可通过 `VerifyOptions::max_nonces_per_key` 调整。
