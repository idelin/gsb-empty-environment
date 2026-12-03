# IS-IS Security Core

面向路由守护进程的可嵌入 C++17 IS-IS 安全核验库。它实现 RFC 5310
Generic Cryptographic Authentication、密钥链有效期切换、LSP/SNP 重放与
回绕防护，以及默认拒绝的 Purge LSP 源身份授权。仅依赖 C++17 标准库。

## 功能

- **RFC 5310 认证 TLV**：Type 10、Authentication Type 3、16 位 Key ID、
  HMAC 摘要。支持 HMAC-SHA-1/224/256/384/512。
- **正确的摘要覆盖**：按 RFC 5310 将认证值替换为 `0x878FE1F3` 重复的
  Apad；对 LSP 同时将 16 位 Fletcher checksum 和 Remaining Lifetime 置零。
- **密钥链**：每个密钥条目带 `[valid_from, valid_until)` 有效期；验证按
  Key ID 精确查找，签名可选择指定 Key ID 或当前最新有效密钥。
- **LSP 序号防护**：按 Level 和 LSP ID 独立维护 32 位高水位。拒绝旧序号
  和同序号重放；仅允许同序号的生命周期递减刷新和合法 Purge。
- **回绕保护**：`0xFFFFFFFF -> 1` 默认需要等待 1260 秒
  （MaxAge + ZeroAgeLifetime）隔离期，隔离期内一律拒绝。
- **CSNP/PSNP 序号防护**：识别 RFC 7602 ESN TLV（Type 11，64 位 ESSN +
  32 位 PSN），按 Level、PDU 类型和调用方给出的链路 scope 独立推进；
  32 位 PSN 回绕仅允许在 ESSN 增大时发生。
- **Purge 防伪造**：只有零 Remaining Lifetime 的 LSP 才是 Purge；Purge
  必须通过认证、只能包含认证 TLV，且 LSP ID 中的 System ID 必须显式列入
  白名单。默认白名单为空，即默认拒绝所有 Purge。
- **可选密钥绑定**：可将 Key ID 绑定到唯一允许的 Purge 源 System ID，降低
  共享域密钥环境下的身份冒用面。
- **失败原子性**：认证、策略或序号任一检查失败时不会推进重放状态。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试不依赖 GoogleTest 等第三方框架，可直接运行：

```sh
./build/isis_security_tests
```

库目标为 `isis_security`，CMake 别名 `isis::security`；安装规则会导出
`isis::security` 目标及公共头文件。

## 嵌入示例

```cpp
#include <isis/security.hpp>

using namespace isis::security;

KeyChain keys;
keys.add(KeyEntry{
    7, HashAlgorithm::Sha256, secret_bytes,
    valid_from, valid_until
});

VerifyOptions options;
options.purge_policy.allow(SystemId{1, 2, 3, 4, 5, 6});
options.purge_policy.key_origin_bindings[7] =
    SystemId{1, 2, 3, 4, 5, 6};  // 可选，但更严格

Verifier verifier(std::move(keys), options);
VerificationResult result = verifier.verify(received_pdu, Clock::now());
if (!result.accepted) {
    // 丢弃 PDU；result.error 给出稳定错误码。
}
```

同一个 `Verifier` 保存重放状态，应由同一个 PDU 处理上下文复用。库不内置
互斥锁，多线程调用方需自行串行化，或为每个并发流创建独立实例。

`Verifier::sign()` 供测试、实验和受控发送端使用。它会更新 PDU 长度并追加
认证 TLV；若下游校验 IS-IS Fletcher checksum，调用方仍需在追加 TLV 后按
ISO 10589 重新计算 LSP checksum。认证摘要本身按 RFC 5310 在 checksum 置零
的条件下计算，因此 checksum 重算不会破坏已生成的认证值。

## 安全语义

### 认证

- Auth TLV：`Type=10`，`Length=3+L`；值依次为 `AuthType=3`、16 位
  Key ID、`L` 字节认证摘要。SHA-1/224/256/384/512 对应 `L` 为
  20/28/32/48/64，TLV Length 为 23/31/35/51/67。
- 发送端摘要覆盖追加认证 TLV 后的完整 PDU；认证值位置在计算时填 Apad。
- LSP 的 Remaining Lifetime 与 checksum 在摘要计算时置零。这意味着它们
  按 RFC 规则不受认证保护，不能把它们作为安全决策依据；Purge 必须依赖
  本库的零生命周期判定、认证与源授权。
- 摘要比较使用常量时间比较，避免明显的比较时序侧信道。

### LSP 序号

- 只接受比该 `(Level, LSP ID)` 高水位更大的序号。
- 同序号且认证摘要不同：视为重放，拒绝。
- 同序号、同认证摘要、仅 Remaining Lifetime 减小：视为正常老化更新。
- 同序号 Purge：在未 Purge 状态下接受；已 Purge 后不接受同序号复活。
- 到达 `0xFFFFFFFF` 后，仅允许序号 `1`，且必须超过隔离期；之后恢复常规
  序号推进。隔离期可配置为 `VerifyOptions::lsp_wrap_quarantine`。

### CSNP/PSNP

- 存在 ESN TLV 时默认验证其重放状态。相同 ESSN 下 PSN 必须严格递增；
  PSN 小于旧值视为陈旧，等于旧值视为重放。
- ESSN 增大时允许 PSN 任意值，包括从 `0xFFFFFFFF` 回绕到 `0`；ESSN
  减小视为陈旧。
- `require_esn_for_snp=true` 可强制 SNP 携带 ESN；默认允许未部署 RFC 7602
  的纯 RFC 5310 网络。
- 链路 scope 由调用方传入，以匹配 RFC 7602 的 per-link 状态语义。

### Purge

Purge 判定为：Level 1/2 LSP 且 Remaining Lifetime 为 0。被接受前必须满足：

1. HMAC 认证成功且密钥在有效期内；
2. PDU 中除唯一认证 TLV 外没有任何其他 TLV；
3. LSP ID 的 System ID 在 `PurgePolicy::allowed_origins` 中；
4. 若配置了 Key ID 到 System ID 的绑定，则绑定必须匹配；
5. 序号检查通过，旧序号撤销不得回放。

默认 `allowed_origins` 为空，因此默认拒绝一切 Purge，避免“安全默认放行”
导致路由撤销攻击。生产部署应只加入确实有权撤销自身 LSP 的源身份。

## 适用范围与边界

- 支持 Level 1/2 的 LSP、CSNP、PSNP；IIH 不在本库认证范围内。
- 当前使用 6 字节 System ID；其他 IS-IS ID Length 会被拒绝。
- 重放高水位保存在内存中。跨守护进程重启的持久化、以及对冷启动重放攻击
  的额外防护由调用方完成。
- 共享密钥本身不能证明“哪台路由器持有密钥”。若多台路由器共享同一 Key ID，
  应使用按路由器唯一的 Key ID 并结合 `key_origin_bindings`，或引入更强的
  非对称身份机制。
- Fletcher checksum 的完整校验不在本库范围内；本库聚焦 RFC 5310 认证、
  重放与 Purge 授权。

## 测试覆盖

`tests/security_tests.cpp` 包含 17 组测试：

- SHA-1/224/256/384/512 与 HMAC 已知向量；
- 独立计算的 RFC 5310 SHA-256 认证摘要参考向量；
- 认证 TLV 长度、Key ID、篡改、未知/过期/未生效密钥；
- 密钥链边界切换与全部五种 RFC 5310 算法；
- LSP 序号推进、同序号篡改、生命周期刷新、Level 隔离与回绕隔离；
- CSNP/PSNP ESN 推进、重放、PSN 回绕、链路 scope、缺失/畸形 ESN；
- 未授权 Purge、未认证 Purge、携带载荷 Purge、密钥源绑定、旧序号 Purge、
  Purge 后同序号复活；
- 认证失败不污染重放高水位。
