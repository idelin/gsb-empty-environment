# MuSig2 密钥聚合与双轮签名核验库

面向 HSM / 分布式阈值签名协调宿主的 BIP-327 MuSig2 核心库。库本身不实现
secp256k1 或哈希算法，也不依赖任何第三方包；调用方通过 `CryptoProvider`
注入 33 字节压缩点运算与标签化 SHA-256。协议状态、编码校验、Rogue-Key
防御、Nonce 重放防护、部分签名核验与 `secnonce` 单次消费锁都在库内完成。

## 核心防线

- `KeySort` / `KeyAgg`：只接受 `0x02`/`0x03` 开头的压缩点，拒绝无穷远点、
  非压缩点和链外点。公钥按字典序排序后计算
  `L = H_KeyAggList(pk_1 || ... || pk_n)`；首个异于 `pk_1` 的键记为
  `second_pk`，其权重为 1，其余键权重为
  `H_KeyAggCoeff(L || pk_i) mod n`。聚合公钥
  `Q = sum(a_i * P_i)` 为无穷远点时立即失败。
- `NonceAggregator`：按 `(session_id, signer_index)` 接收 66 字节
  `R1 || R2`。两个分量都必须是在曲线上的压缩点；同一签名者的重复提交、
  同会话跨签名者复用以及跨会话复用同一 `(R1, R2)` 都会被拒绝。
  聚合分量若为无穷远点，按 BIP-327 替换为生成元 `G`。
- 双轮签名：`b = H_MuSigNonceCoef(agg_nonce || xonly(Q) || msg)`，
  `R = R1 + b*R2`，奇数 Y 时取反；`e = H_BIP0340Challenge(xonly(R) ||
  xonly(Q) || msg)`。核验严格检查 `0 <= s_i < n` 以及
  `s_i*G == R_i' + e*gacc*a_i*P_i`。
- `PartialSigner`：`PartialSign` 一进入就通过原子交换标记 `secnonce`
  已消费，并立即用 volatile 写清零 `secnonce` 与私钥副本；任何后续调用
  返回 `ErrorCode::NonceReuseForbidden`。即使本次签名因参数错误失败，
  `secnonce` 也不会恢复。
- 聚合阶段逐份核验部分签名。失败的份额通过
  `Musig2Error::signer_index()` 精确返回签名者下标，便于定位恶意节点。

## 文件布局

- `include/musig2/musig2.h`：公共 API 与调用方注入接口。
- `src/musig2.cpp`：密钥聚合、Nonce 聚合、双轮签名与聚合。
- `src/detail/int256.h`、`src/detail/scalar.h`：无依赖的标量模运算。
- `tests/test_backend.*`：测试用纯 C++ secp256k1 群运算与 SHA-256。
- `tests/test_musig2.cpp`：C++17 单元测试。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

测试覆盖多方双轮签名、`Q` 为无穷远点拒收、`second_pk` 边界（含全相同
公钥）、Rogue-Key 拦截、奇偶 `gacc`/Nonce 路径、`secnonce` 复用阻断、
同会话覆盖、跨会话 `pubnonce` 重放、无穷远点拒收与聚合替换、恶意部分
签名定位，以及 BIP-340 最终验签。

## 调用方注入接口

```cpp
class CryptoProvider {
 public:
  virtual bool IsValidPoint(const PubKey&) const = 0;
  virtual PubKey PointAdd(const PubKey&, const PubKey&) const = 0;
  virtual PubKey PointMul(const PubKey&, const ScalarBytes&) const = 0;
  virtual PubKey Generator() const = 0;
  virtual std::vector<std::uint8_t> TaggedSha256(
      std::string_view tag, const std::uint8_t* data,
      std::size_t size) const = 0;
};
```

约定：

- 点统一使用 SEC1 33 字节压缩编码，全零 33 字节表示无穷远点。
- `PointAdd` 必须支持无穷远点作为输入；`PointMul` 的标量保证在
  `[0, n)` 内，0 返回无穷远点。
- `TaggedSha256` 实现
  `SHA256(SHA256(tag) || SHA256(tag) || data)`，返回值必须恰好 32 字节。
- `CryptoProvider` 的生命周期必须覆盖使用它的聚合器、签名器和会话对象。

## 最小使用流程

```cpp
musig2::KeyAggregate keys = musig2::KeyAgg(provider, pubkeys);

musig2::NonceAggregator nonces(provider);
nonces.Submit(session_id, 0, signer0.PublicNonce());
nonces.Submit(session_id, 1, signer1.PublicNonce());
auto agg_nonce = nonces.Aggregate(session_id, 2);

musig2::SigningSession session = musig2::PrepareSigningSession(
    provider, keys, agg_nonce, message);

auto s0 = signer0.PartialSign(session, 0);
auto s1 = signer1.PartialSign(session, 1);
musig2::Signature signature =
    musig2::AggregatePartialSignatures(provider, session, {s0, s1});
```

`secnonce` 的生成、私钥存储和随机源由 HSM/调用方负责。每个 `secnonce` 必须
新鲜、不可预测且只交给一个 `PartialSigner` 对象；库内的单次消费锁不能替代
HSM 对密钥材料的隔离与审计。`NonceAggregator` 的重放指纹保存在当前对象
生命周期内；若协调服务会重启，跨进程的 `pubnonce` 重放防护需要由上层持久化
审计/存储配合完成。
