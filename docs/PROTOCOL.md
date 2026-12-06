# GSB-Auth 协议与实现说明

本文档定义 `gsb::auth` 库的线格式、密钥派生、状态机与安全防护。协议形态对应
ISO/IEC 11770-2 Mechanism 6：对称共享密钥下的三遍双向挑战-响应，双方各贡献一个
16 字节随机种子（`rA`/`rB`），并通过密钥确认标签证明各自持有派生会话密钥。

## 1. 实体与配置

- 发起方 A：`PeerConfig.local_id = idA`，`peer_id = idB`，角色 `Initiator`。
- 响应方 B：`local_id = idB`，`peer_id = idA`，角色 `Responder`。
- 双方共享长期对称密钥 `K`（建议 16/32 字节，带外预置、按实体对独立）。
- 实体标识为 UTF-8 文本，长度 1..48（固定编码域宽 `kEntityIdMax = 48`），
  不含 NUL；TLV 编码同样执行该策略上限。
- 每个 `AuthPeer` 单会话工作；`reset()` 清除会话材料但保留重放/反射缓存。

## 2. 消息流程

```
A (Initiator)                                     B (Responder)
  生成 rA (16B CSPRNG), tA
  M1 = Frame(Init,   I2R, idA, idB, tA, rA, rB=0, sealed="")
  ----------------------------->
                                                  校验 M1（标识/时间/nonce 缓存）
                                                  生成 rB, tB
                                                  派生方向密钥 R2I
                                                  构造内层载荷 P2 并 AES-GCM 密封
  M2 = Frame(Respond, R2I, idA, idB, tB, rA, rB, sealed=GCM_R2I(P2, AAD(M2)))
  <-----------------------------
  校验 M2（状态/标识/时间/rA 回显/rB 缓存）
  派生 R2I 密钥 -> GCM 打开 -> 校验 P2 字段与 confirmB
  A 在此刻已认证 B，建立会话密钥
  派生方向密钥 I2R
  构造 P3 并密封
  M3 = Frame(Confirm, I2R, idA, idB, tA3, rA, rB, sealed=GCM_I2R(P3, AAD(M3)))
  ----------------------------->
                                                  校验 M3（状态/标识/时间/双边 nonce）
                                                  派生 I2R 密钥 -> GCM 打开
                                                  -> 校验 P3 字段与 confirmA
                                                  B 建立会话；M3 无应答
```

方向常量：`I2R = 1`（M1/M3），`R2I = 2`（M2）。方向同时进入 KDF info、AAD 与
密文载荷，实现方向域分离。

## 3. 外层帧

所有多字节整数均为大端（network order）。两种编码共享逻辑结构 `AuthFrame`。

### 3.1 定长编码（`FrameCodec::Fixed`，魔数 `GSBF`）

| 偏移 | 长度 | 字段 | 说明 |
|---:|---:|---|---|
| 0 | 4 | magic | `47 53 42 46` = `"GSBF"` |
| 4 | 1 | version | `1` |
| 5 | 1 | stage | 1=Init, 2=Respond, 3=Confirm |
| 6 | 1 | direction | 1=I2R, 2=R2I（须与 stage 匹配） |
| 7 | 1 | flags | 保留，必须为 `0` |
| 8 | 2 | total_len | 整帧精确长度 |
| 10 | 8 | timestamp_ms | 发送方毫秒时间戳（u64 BE） |
| 18 | 48 | initiator_id | UTF-8 + NUL 终止，剩余字节必须全 0 |
| 66 | 48 | responder_id | 同上 |
| 114 | 16 | r_a | 发起方挑战 |
| 130 | 16 | r_b | 响应方挑战（M1 全 0） |
| 146 | 2 | sealed_len | M1=0；M2/M3=118 |
| 148 | N | sealed | M2/M3：102B 内层明文 + 16B GCM tag |

精确尺寸：M1 = 148 字节；M2/M3 = 266 字节。解码器要求 `输入长度 == total_len ==
按 stage 推导的精确尺寸`，因此截断与追加填充字节都会被拒绝；标识域 NUL 之后的
非零字节视为填充异常。

### 3.2 TLV 编码（`FrameCodec::Tlv`，魔数 `GSBT`）

魔数后为若干 TLV：`tag:u8 | length:u16 BE | value:length`。

| tag | 字段 | value 长度 |
|---:|---|---:|
| 1 | version | 1（=1） |
| 2 | stage | 1 |
| 3 | direction | 1 |
| 4 | timestamp_ms | 8 |
| 5 | initiator_id | 1..48 UTF-8 |
| 6 | responder_id | 1..48 UTF-8 |
| 7 | r_a | 16 |
| 8 | r_b | 16 |
| 9 | sealed | M2/M3 存在且 ≥16；M1 不得存在 |

解码器要求：TLV 头/值不越界；tag 取值 1..9 且不重复（未知 tag 拒绝，封闭集合）；
必填 tag 1..8 齐全；整体 ≤ 4096 字节；stage/direction 匹配；遍历后恰好消费完
输入（残余字节若不能构成合法 TLV 或为未知 tag 即拒绝）。

### 3.3 AEAD 关联数据 AAD

`AAD(frame)` 为规范字节串（不含 sealed，避免密封前自引用）：

```
"GSB-AUTH-AAD/V1"
|| u8(version=1) || u8(stage) || u8(direction) || u8(flags=0)
|| u64be(timestamp_ms)
|| u16be(len(idA)) || idA
|| u16be(len(idB)) || idB
|| r_a || r_b
```

AAD 由解码后的逻辑字段重建，因此定长/TLV 两种编码对同一逻辑帧产生相同 AAD；
任何头部字段篡改都会使 GCM 标签校验失败。

## 4. 内层密文载荷 `StepPayload`（固定 102 字节，GCM 明文）

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 4 | magic `"GSP1"` |
| 4 | 1 | version `1` |
| 5 | 1 | direction（M2=2，M3=1） |
| 6 | 48 | target_id（目标实体标识，固定域 + 严格 NUL 填充） |
| 54 | 16 | r_a（双边随机数回显） |
| 70 | 16 | r_b（双边随机数回显） |
| 86 | 16 | confirm（密钥确认标签，HMAC-SHA256 截断前 16 字节） |

`sealed = AES-128-GCM-Seal(key=K_enc_d, iv=IV_d, AAD=AAD(outer),
plaintext=StepPayload)`，输出 `ciphertext || tag(16)`，总长 102+16=118。

接收方先以常量时间比较校验 GCM tag，通过后才解密并解码内层；随后逐项校验
direction、`r_a/r_b` 与本会话一致、`target_id == 本机 local_id`，最后常量时间
比较确认标签。任一失败返回对应错误码；确认失败触发整会话回滚。

## 5. 密钥派生（SHA-256 HKDF）

```
salt = r_a || r_b                 # 双方各贡献 16B 高熵种子
PRK  = HKDF-Extract-SHA256(salt, K)
```

对每个方向 `d ∈ {R2I=2 (M2), I2R=1 (M3)}`，以

```
info_d = "GSB-AUTH/KDF-DIR/V1" || u8(d)
       || u16be(len(idA)) || idA || u16be(len(idB)) || idB
OKM_d  = HKDF-Expand-SHA256(PRK, info_d, 60)
K_enc_d = OKM_d[0..16]    # AES-128-GCM 密钥
K_mac_d = OKM_d[16..48]   # HMAC-SHA256 确认密钥
IV_d    = OKM_d[48..60]   # 12 字节 GCM nonce
```

主会话密钥：

```
K_session = HKDF-Expand-SHA256(PRK,
            "GSB-AUTH/KDF-SESSION/V1" || u16be(len(idA))||idA
            || u16be(len(idB))||idB, 32)
```

方向信息串中的方向字节与标识长度前缀消除了跨方向/跨标识的密钥混淆；每个方向密钥
仅用于一条消息，IV 由同一传输上下文确定性派生（等价于每会话每方向唯一）。

确认标签：

```
confirm_d = HMAC-SHA256(K_mac_d,
              "GSB-AUTH/CONFIRM/V1" || u8(d)
              || u16be(len(target_id)) || target_id
              || u16be(len(idA)) || idA
              || u16be(len(idB)) || idB
              || r_a || r_b)[0..16]
```

M2 中 `target_id = idA`（B 向 A 确认），M3 中 `target_id = idB`（A 向 B 确认）。
确认标签在 GCM 密文之内，既受 GCM 完整性保护，又以独立 MAC 密钥显式证明
“对端持有派生密钥”，对应 Mechanism 6 的 key confirmation 目标。

## 6. 状态机与错误处理

状态：`Idle → WaitRespond`（A 发出 M1）；`Idle → Responding`（B 接受 M1 并发出 M2）；
`WaitRespond → Established`（A 成功校验 M2 并发出 M3）；
`Responding → Established`（B 成功校验 M3）。任何 M2/M3 校验失败执行 `rollback()`：
清空 `pending_` 与 `session_`，状态置 `Failed`，返回 `AuthError`；
`reset()` 回到 `Idle`。M1 的重放/时间/标识错误不创建会话。

主要错误码：`MalformedFrame`（结构/截断/填充/TLV）、`UnsupportedVersion`、
`InvalidStage`、`UnexpectedStage`、`DirectionMismatch`、`IdentityMismatch`、
`ChallengeMismatch`、`TimestampExpired`、`TimestampFuture`、`DuplicateNonce`、
`ReflectionDetected`、`CryptoFailure`（GCM/AES）、`KeyConfirmationFailed`、
`InvalidState`、`InvalidNonce`、`FrameTooLarge`、`InvalidConfig`、`RngFailure`。

时间窗口：`frame.timestamp_ms` 需满足
`now - ttl ≤ ts ≤ now + future_skew`（默认 TTL 30s、未来偏移 5s，可配置；
时钟通过 `IClock` 注入）。

重放缓存 `ReplayCache`：以 16B nonce 为键、带过期时间与固定容量 FIFO 淘汰；
B 在 M1 处理时登记 `rA`，A 在 M2 处理时登记 `rB`，B 在 M3 成功后登记 `rB`。

反射台账 `ReflectionLedger`：记录本机发出的每一帧原始字节的 SHA-256（有界 FIFO）。
收到帧时先比对台账，命中即 `ReflectionDetected`；此外状态机对“收到本机角色才会
发出的阶段/方向”（A 收到 Init/Confirm；B 收到 Respond）做语义反射识别。

## 7. 攻击防御对照

| 攻击 | 防御点 | 对应测试 |
|---|---|---|
| 反射：把自身发出的 M3/M2 密文块回灌充当对端响应 | 字节哈希反射台账 + 阶段/方向语义检查 + 方向分离密钥/AAD | `test_reflection_self_ciphertext`、`test_reflection_cross_session_stale_block` |
| 标识置换导致未知密钥共享（UKS） | 外层头 ID 与配置 `local/peer` 严格匹配；AAD 认证头 ID；内层 `target_id == local_id`；KDF 绑定 ID 与 K | `test_identity_swap_rejected`、`test_payload_target_id_substitution`、`test_unknown_key_share_cross_key_rejected` |
| 重复随机数/重放 M1 | TTL nonce 缓存拒绝重复 `rA` | `test_duplicate_nonce_replay_rejected` |
| 旧会话 M2 重放进新会话 | M2 内 `rA` 必须等于当前 pending；时间窗；`rB` 缓存 | `test_duplicate_nonce_replay_rejected`（ChallengeMismatch）、`test_expired_and_future_frames_rejected` |
| 过期/未来帧 | 毫秒时间戳窗口（TTL + future skew），时钟可注入 | `test_expired_and_future_frames_rejected` |
| 截断/填充/畸形帧 | 定长精确尺寸与严格 ID 填充；TLV 边界/标签/重复/未知检查；GCM 最短 tag 与常量时间校验 | `test_frames_*`、`test_state_machine_rejects_abnormal_frames`、`test_gcm_tamper_and_truncation` |
| 密文篡改/错误密钥/错误 AAD | AES-128-GCM 认证标签（常量时间比较，先验 tag 后解密） | `test_gcm_known_vectors`、`test_gcm_tamper_and_truncation`、`test_identity_swap_rejected` |
| 密钥确认失败（密钥不一致/确认标签损坏） | 独立 HMAC 确认标签校验 + 失败回滚，会话材料清除，可重置恢复 | `test_key_confirmation_failure_rollback_initiator/responder` |

## 8. 密码学正确性验证

- SHA-256：空串、`abc`、56 字节双块向量（与 `shasum`/Node 一致）。
- HMAC-SHA256：RFC 4231 Case 1。
- AES-128：FIPS-197 附录向量
  key=`000102...0f`、pt=`001122...ff` → `69c4e0d86a7b0430d8cdb78070b4c55a`。
- AES-128-GCM：SP800-38D/NIST 零密钥向量（空明文 tag
  `58e2fcce...455a`；16 零字节 ct `0388dace...fe78`、tag `ab6e47d4...bddf`）
  以及两组 Node `crypto` 生成的带 AAD/非块长向量。
- HKDF-SHA256：RFC 5869 Test Case 1（L=42，OKM
  `3cb25f25...185865`）。
- 协议级互操作：`tools/interop_verify.js` 用 Node 独立复算并验证 C++ 发射的 M2
  向量（KDF/IV/AAD/GCM/内层布局/确认标签/定长帧几何）。

## 9. 嵌入式集成要点

- 仅使用标准库（`<array>/<vector>/<string>/<cstdint>/<cstring>/<chrono>/<random>/
  <memory>/<deque>/<algorithm>/<cstdio>` 等），无第三方依赖、无全局可变状态
  （AES S 盒为函数内静态常量，线程安全初始化）。
- 可在 `-fno-exceptions -fno-rtti` 下编译库；协议错误一律经 `Result`/`AuthError`
  返回。`std::vector/string` 的分配失败仍可能抛出 `std::bad_alloc`（标准库语义），
  资源受限目标可替换为固定容量容器或在集成层捕获。
- 内存有界：帧上限 4096B；nonce 缓存与反射台账容量可配置（默认 256/32，FIFO）；
  固定帧尺寸编译期常量。
- 熵源：生产应注入硬件 TRNG/安全元件实现的 `IRng`；时钟注入 RTC/单调时钟实现的
  `IClock`，并按部署安全策略设置 TTL 与时钟偏移。
- 传输层只需透明承载 `encode*` 产出的字节（CAN 上可按 ISO-TP/多帧传输，
  以太网/SOME-IP/TCP/UDP 可直接封装）；本库不绑定具体传输。
