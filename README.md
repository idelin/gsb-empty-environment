端到端加密消息网关采用 HPKE（RFC 9180）的 `mode_auth` 与 `mode_auth_psk` 模式，在单次非交互封装中同时保证机密性与发送方认证。若实现未按 `suite_id` 构造 `LabeledExtract`/`LabeledExpand`、允许 `mode_base` 绕过认证、混用 PSK、在 AEAD 验签失败时误增序号引发失步，或允许序号回绕复用 Nonce，都将破坏安全保证。为该宿主实现零第三方依赖的 C++17 HPKE 密钥调度与状态机库，KEM、HKDF 与 AEAD 由调用方回调注入。

核心不变量：
1. **套件白名单与防降级**：支持 `kem_id`（`0x0010` P-256、`0x0020` X25519）、`kdf_id`（`0x0001` HKDF-SHA256、`0x0002` HKDF-SHA384）与 `aead_id`（`0x0001` AES-128-GCM、`0x0002` AES-256-GCM、`0x0003` ChaCha20-Poly1305、`0xFFFF` Export-Only）。要求发送方认证时拒绝 `mode_base`/`mode_psk`，仅放行 `mode_auth`/`mode_auth_psk`；`0xFFFF` 禁用 `Seal`/`Open`。
2. **`LabeledExtract`/`LabeledExpand` 与 PSK 约束**：构造 `suite_id = "HPKE" || I2OSP(kem_id,2) || I2OSP(kdf_id,2) || I2OSP(aead_id,2)` 与 `"HPKE-v1"` 标签；强检 `mode_auth_psk` 下 `psk`（`>= 32B`）与 `psk_id` 均非空，`mode_auth` 下均空；由共享密钥与 `mode || psk_id_hash || info_hash` 派生 `key`、`base_nonce` 与 `exporter_secret`，强绑定 `info`。
3. **Nonce 派生、序号锁死与失败不失步**：按 `base_nonce XOR I2OSP(seq, Nn)` 计算 Nonce；`seq` 触达 `max_seq` 返回 `MessageLimitReached` 并永久锁死；`Open` 失败不递增 `seq`；强绑定 `aad`，校验 `Export(ctx, L)` 满足 `L <= 255 * Nh`。

附带 CMake 脚本与 C++17 单测，覆盖 `mode_auth`/`mode_auth_psk` 收发与 `Export`、`mode_base` 降级、非法 PSK、`info`/`aad` 篡改、错误密文不推进 `seq` 及触达 `max_seq` 锁死。
