联邦机构门禁与工作站读卡器中间件在通过 PC/SC 通道执行 NIST SP 800-73-4 PIV 智能卡强认证时，若仅校验末端加密响应而忽略 APDU 响应体里的 BER-TLV 结构约束与卡片状态迁移，攻击者可利用中继读卡器注入非最短 BER 长度编码、在 `7C` 动态认证模板内夹带重复子标签覆盖 `81` 挑战值，或将伪造的 `CHUID`（Card Holder Unique Identifier）与另一张合法卡的 `GENERAL AUTHENTICATE` 响应拼接，进而冒充高权限持卡人。请为该 C++17 读卡器安全中间件构建一套可嵌入的静态库（不引入第三方库，采用标准 C++17 与自实现或调用方注入的密码学原语回调），负责解析与核验 PIV 认证全流程报文并维护单卡会话状态机。

具体机制与不变量要求如下：
1. **严格 BER-TLV 解码（ISO/IEC 7816-4）**：支持单字节与多字节 Tag（首字节低 5 位全 1 时持续读取后续字节直至最高位为 0，拒绝超长或冗余前导零编码）以及定长 Length（禁止不定长 `0x80`、禁止非最短形式如用 `81 05` 表示 5、禁止截断与尾随脏字节）；同一构造容器内出现重复的关键子标签必须直接拒收。
2. **`CHUID` 与 `FASC-N` 绑定校验**：解析 `53` 数据对象内的 `30`（`FASC-N`，固定 25 字节按 5 位 BCD 含奇偶校验与起止哨兵解码）、`34`（16 字节 GUID）、`35`（8 字节 ASCII `YYYYMMDD` 过期日）及 `3E`（Asymmetric Signature）；核对 `FASC-N` 每个 5 位字符的奇校验位、LRC 校验位以及卡片未过期，并校验调用方注入的验签回调覆盖规范化后的待签数据区间（包含 `30`/`34`/`35` 等标签顺序，不含 `3E` 自身）。
3. **`GENERAL AUTHENTICATE`（`INS=0x87`）状态机与 `7C` 模板约束**：针对单向内部认证（`81` Challenge -> `82` Response）与双向认证（`80` Witness / `81` Challenge / `82` Response），强制按 `SELECT PIV AID (A0 00 00 03 08 00 00 10 00 01 00)` -> `VERIFY PIN (INS=0x20)` -> `GENERAL AUTHENTICATE` 顺序推进；若卡片状态处于 PIN 锁定（剩余重试计数为 0 或返回 `69 83`）或未通过当前会话 `VERIFY`，不得放行依赖 PIN 保护的密钥槽（如 `9A`/`9C`/`9D`）。
4. **密钥槽与算法标识一致性**：强制校验 `P1`（Algorithm ID，如 `0x07` RSA-2048、`0x11` ECC P-256、`0x14` ECC P-384）与 `P2`（Key Reference，如 `9A`/`9C`/`9D`/`9E`）匹配策略表；禁止将免 PIN 的卡片认证槽 `9E` 冒充需 PIN 的身份认证槽 `9A` 或数字签名槽 `9C`。

在库接口中暴露 `PivSession`、`ChuidDocument`、`BerTlvNode` 与 `VerifyResult`（含结构化错误码与拒绝原因），附带 CMake 构建脚本与零外部依赖单元测试，完整覆盖合法双向认证、非最短 BER 长度注入、重复 `81` 标签覆盖、`FASC-N` 奇偶校验篡改、过期 `CHUID`、跳过 `VERIFY` 直接请求 `9A` 槽以及用 `9E` 槽响应冒充 `9A` 槽等对抗用例。

---

# PIVGuard 实现说明

本目录是上述任务的交付实现：一个**仅依赖标准 C++17**、**零第三方库**的可嵌入静态库 `pivguard`，负责严格解析/核验 NIST SP 800-73-4 PIV 的 `CHUID`（`53`）与 `GENERAL AUTHENTICATE`（`INS=0x87`，`7C` 模板）报文，并维护单卡会话状态机。密码学原语全部由调用方以回调注入，库本身不实现任何算法。

## 目录结构

- `include/pivguard/result.hpp` — `VerifyResult`、`ErrorCode` 结构化错误码、日期/十六进制工具。
- `include/pivguard/ber_tlv.hpp` / `src/ber_tlv.cpp` — 严格 BER-TLV（ISO/IEC 7816-4）帧解码与最短编码。
- `include/pivguard/fascn.hpp` / `src/fascn.cpp` — 25 字节 FASC-N 的 5 位 BCD 奇校验、起止/分隔哨兵与 LRC。
- `include/pivguard/chuid.hpp` / `src/chuid.cpp` — `53` 内 `30/34/35/3E` 解析、顺序/重复/长度约束、过期与验签区间规范化。
- `include/pivguard/piv_policy.hpp` / `src/piv_policy.cpp` — `P1` 算法 ID × `P2` 密钥槽策略表与 PIN 保护边界。
- `include/pivguard/apdu.hpp` / `src/apdu.cpp` — APDU 帧/SW 解析与 SELECT AID、VERIFY PIN、GET CHUID 构造。
- `include/pivguard/piv_session.hpp` / `src/piv_session.cpp` — `PivSession` 状态机与 `7C` 模板解析/核验。
- `tests/` — 自研迷你测试框架与 45 个用例（含任务点名的全部对抗场景）。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行测试二进制：
./build/pivguard_tests
```

也可在自己的 CMake 工程中 `add_subdirectory(pivguard-workspace)` 后链接目标 `PivGuard::pivguard`（或 `pivguard`），头文件入口为 `#include <pivguard/pivguard.hpp>`。

> macOS 若仅安装 Command Line Tools 且 `xcode-select` 无活跃开发者目录，`/usr/bin/ar` shim 会报错；CMakeLists 会自动改用 `/Library/Developer/CommandLineTools/usr/bin/ar`。

## 核心不变量

- **BER-TLV**：支持单字节与多字节 Tag（低 5 位全 1 时按高位续读，拒绝超长链与冗余前导零）；仅接受定长且最短的 Length（拒绝 `0x80` 不定长、`81 05` 表示 5、长度首字节前导零）；声明长度不得越界；根/容器序列必须完整消费，拒绝截断与尾随脏字节；同一容器内关键子标签重复即 `BerDuplicateTag`/`ChuidDuplicateField`/`GaDuplicateSubtag`。
- **PIV 标签位约定**：`53` 是 CHUID 容器；其内部 `30/34/35/3E` 与 GA 的 `7C` 子项按协议做**扁平 TLV 序列**解析（PIV 的 `30` 等标签字节虽带 BER constructed 位模式，值却是不透明定长数据，不能按 P/C 位递归）。通用递归树能力由 `BerTlvNode::parseTree` 提供。
- **FASC-N**：固定 25 字节 → 40 个 5 位字符；逐字符奇校验；首字符 `11010`（SS）、规范位置的 `10110`（FS）与第 39 字符 `11111`（ES）；第 40 字符为前 39 个 5 位码的纵向 XOR（LRC）。
- **CHUID 绑定**：`30`=25B FASC-N、`34`=16B GUID、`35`=8B ASCII `YYYYMMDD`（真实日历日期）、`3E`=签名；关键标签必须唯一且按 `30<34<35<3E` 顺序出现；过期判定为 `today > expiry`（到期当日仍有效，日期可注入以便测试）；验签回调收到的 `canonicalSignedRegion` 是 `encodeTlv(30,…)+encodeTlv(34,…)+encodeTlv(35,…)` 的规范化 TLV 区间，**不含 `3E`**。
- **会话状态机**：`SELECT PIV AID (A0 00 00 03 08 00 00 10 00 01 00)` 成功后进入 `Selected`；`VERIFY PIN (INS=0x20,P2=0x80)` 成功进入 `PinVerified`；`69 83` 或 `63 C0`（重试计数 0）进入 `PinLocked`。`9A/9C/9D` 为 PIN 保护槽，未 VERIFY 或 PIN 锁定时 `beginGeneralAuthenticate` 直接拒绝；`9E` 为免 PIN 卡片认证槽，SELECT 后即可使用。
- **GA `7C`**：单向 `7C{81 Challenge}`→响应 `7C{82 Response}`；双向 `7C{80 Witness,81 Challenge}`→`82`。`80/81/82` 重复即拒收；响应必须与本次会话登记的挑战/见证转录（规范 `80/81` TLV 拼接）绑定，并经 `GaResponseVerifier(P1,P2,transcript,signature)` 按**所请求槽位的密钥**验签——因此 `9E` 的合法响应无法通过 `9A` 请求的槽位密钥校验，跨卡拼接同样失败。
- **策略表**：`P1∈{0x07 RSA-2048,0x11 ECC P-256,0x14 ECC P-384}` 与 `P2∈{0x9A,0x9C,0x9D,0x9E}` 的组合必须在表内；未知 P1/P2 返回 `UnknownAlgorithm`/`UnknownKeyReference`/`SlotAlgorithmMismatch`。

## 用法片段

```cpp
pivguard::PivSession session;
auto selectResp = card.transmit(session.buildSelectAidCommand());
if (!session.handleSelectResponse(selectResp).ok()) { /* reject */ }

auto verifyResp = card.transmit(session.buildVerifyPinCommand("123456"));
auto pinResult = session.handleVerifyResponse(verifyResp); // 69 83 / 63 Cn 已结构化

pivguard::GaRequest req;
req.algorithmId = 0x07;   // RSA-2048
req.keyReference = 0x9A;  // PIN-protected PIV Authentication
req.mutual = true;
req.witness = freshWitness;
req.challenge = freshChallenge;

pivguard::Bytes command;
auto begin = session.beginGeneralAuthenticate(req, command); // 状态+策略闸门
if (!begin.ok()) { /* begin.code 即结构化错误码 */ }
auto gaResp = card.transmit(command);
auto result = session.handleGeneralAuthenticateResponse(gaResp, mySlotVerifier, &outcome);
```

CHUID 核验：

```cpp
pivguard::ChuidDocument chuid;
auto r = pivguard::verifyChuid(chuidApduBody, myChuidIssuerVerifier,
                               /*todayYyyymmdd=*/20261203, &chuid);
// r.code == ErrorCode::ChuidExpired / FascnParity / SignatureRejected ...
```

测试中的 `tests/fixtures.hpp` 用一个确定性 keyed-MAC 充当注入验签回调（仅测试用途，非密码学），并为每个槽位维护独立密钥环，从而精确验证转录绑定与 `9E→9A` 冒充/跨卡拼接被拒。

## 测试覆盖（45 用例，全部通过）

- 合法双向认证（`session_legal_mutual_general_authenticate`）、合法单向 `9E`（`session_legal_unilateral_9e_without_pin`）。
- 非最短 BER 长度注入（`ber_non_minimal_length_8105_injection_rejected`、`chuid_non_minimal_length_injection_rejected`、`ga_non_minimal_length_in_response_rejected`）。
- 重复 `81` 标签覆盖（`ga_duplicate_81_override_rejected`，模板层与会话边界）、重复 GUID（`chuid_duplicate_guid_field_rejected`）。
- FASC-N 奇偶篡改（`fascn_parity_tamper_rejected`）、保持奇偶的 LRC 篡改（`fascn_lrc_tamper_with_valid_parity_rejected`）、哨兵/长度错误。
- 过期 CHUID（`chuid_expired_rejected`，含到期当日边界）、非法日期、错误签发密钥、缺失回调、GUID 篡改破坏签名绑定。
- 跳过 VERIFY 直接请求 `9A/9C/9D`（`session_skip_verify_requests_9a_rejected`）、`69 83` 与 `63 C0` PIN 锁定、`63 C2` 剩余计数。
- `9E` 响应冒充 `9A`（`session_9e_response_cannot_impersonate_9a`）、跨卡 CHUID+GA 拼接（`cross_card_chuid_and_ga_response_splice_rejected`）。
- 协议常量字节断言（SELECT AID / VERIFY PIN / GET CHUID）、BER 多字节 Tag、不定长、截断、尾随脏字节、最短长度编码、策略表未知算法/槽位、会话 reset 等。

另在 ASan+UBSan 下运行过 38 万次随机/变异输入的解析模糊冒烟，无内存或未定义行为问题。
