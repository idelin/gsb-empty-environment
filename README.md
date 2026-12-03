托管密钥安全模块（HSM）与分布式阈值签名协调服务采用 BIP-327 MuSig2 协议让多方协同生成单一 Schnorr 聚合签名。对抗环境下，恶意参与方常构造抵消诚实方公钥的 Rogue-Key、诱使节点用同一份本地 `secnonce` 对两条消息或不同聚合 Nonce 签名从而提取私钥、首轮提交无穷远点破坏聚合，或次轮注入伪造部分签名。面向该协调宿主构建零第三方依赖的 C++17 MuSig2 密钥聚合与双轮签名核验库，secp256k1 群运算与标签化 SHA-256 回调由调用方注入。

核心机制与防线：
1. **`KeySort` 与 `KeyAgg` 抗 Rogue-Key 聚合**：校验公钥为 33 字节压缩点（`0x02`/`0x03`，拒绝无穷远点与非压缩点）；字典序排序后计算 `L = H_agglist(pk_1 || ... || pk_n)`，定位首个异于 `pk_1` 的 `second_pk`，按规范赋权（`pk_i == second_pk` 时 `a_i = 1`，其余 `a_i = H_aggcoef(L || pk_i) mod n`），求得聚合公钥 `Q = sum(a_i * P_i)` 与翻转符号 `gacc`；若 `Q` 为无穷远点立即拒收。
2. **第一轮 `NonceAgg` 与防重放**：各参与方为 `(session_id, signer_index)` 提交 66 字节 `pubnonce = R1 || R2`；校验两点在曲线上、禁止同会话覆盖提交与跨会话复用 `pubnonce`；求和得 `R_agg1`/`R_agg2`，分量退化为无穷远点时按 BIP-327 以生成元 `G` 替代。
3. **第二轮部分签名校验与聚合**：计算 `b = H_non(agg_nonce || xonly(Q) || msg)`、有效 Nonce `R = R_agg1 + b * R_agg2`（奇数 Y 取反）与 `e = H_sig(xonly(R) || xonly(Q) || msg) mod n`；`PartialSigVerify` 核验 `0 <= s_i < n` 且 `s_i * G == R'_i + e * gacc * a_i * P_i`，通过后聚合为 64 字节 BIP-340 签名。
4. **`secnonce` 单次消费锁**：本地 `secnonce` 一经 `PartialSign` 立即标为已消费并清零内存，再次复用必须返回 `NonceReuseForbidden`。

附带 CMake 配置与 C++17 单元测试，覆盖多方双轮签名、`second_pk` 边界、Rogue-Key 拦截、`secnonce` 复用阻断、跨会话 `pubnonce` 重放与恶意部分签名定位。
