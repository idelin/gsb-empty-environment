企业级无线接入点（AP）与终端安全协议栈在落实 IEEE 802.11w 受保护管理帧（PMF, Protected Management Frames）机制时，需同时保护单播与组播鲁棒管理帧，防止空口攻击者注入伪造的明文 Deauthentication/Disassociation 帧强制踢下线合法终端，或伪造虚假 Association 请求借机触发会话重置。请为该 C++17 无线安全宿主实现可嵌入的 802.11w 管理帧保护与 SA Query 防劫持引擎。

帧结构解析与双密码学原语：引擎须按小端序解析 802.11 MAC 管理帧头（24 字节：`Frame Control` 含 Type=`0`、Subtype、`Protected Frame` 位、`Retry`/`PwrMgt`/`MoreData`、`Duration`、`A1`/`A2`/`A3` 三个 6 字节 MAC 地址与 2 字节 `Sequence Control`）及两类保护载荷——1）单播鲁棒管理帧（Deauth、Disassoc、Robust Action）：载荷前导 8 字节 CCMP 头（`PN0`、`PN1`、保留字节、`KeyID` 含 `ExtIV=1`、`PN2`–`PN5` 共同拼装 48 位 Packet Number），尾部为 8 字节 MIC；内部自行实现标准 AES-128-CCM，严格按 IEEE 802.11 规范将 `Frame Control` 中的 `Retry`/`PwrMgt`/`MoreData` 及 `Sequence Control` 中的分片号以外高位清零以构造 AAD，并组装 13 字节 Nonce（第 0 字节含管理帧标志位 `0x10` + `A2` 6 字节 + 48 位大端 `PN`）；2）广播/多播鲁棒管理帧：帧尾携带 18 字节 Management MIC Information Element（`MMIE`：Element ID `76`、Length `16`、2 字节小端 `KeyID`、6 字节小端 48 位 `IPN`、8 字节截断 `MIC`）；内部自行实现标准 AES-128-CMAC（BIP-CMAC-128），认证输入由掩码后的 2 字节 `Frame Control`、`A1`、`A2`、`A3`、管理帧体与 MIC 字段置零的 `MMIE` 串联而成，所有标签比对采用常量时间。

耦合状态机与抗攻击约束：1）明文管理帧拦截与 SA Query 状态机：对于已建立 PMF 安全关联（`PMF_ACTIVE`）的对端，收到 `Protected Frame=0` 的单播 Deauthentication/Disassociation 帧或携带同一 MAC 地址的未加密 Association Request 时，严禁直接拆除现有会话，必须启动 SA Query 流程——向现有会话发送经 CCMP 加密的 `SA Query Request`（Action Category `8`、`Action=0`、随机 2 字节 `Transaction ID`），仅当在超时阈值内未收到匹配的已加密 `SA Query Response`（`Action=1` 且 `Transaction ID` 精确一致）时才允许释放关联；收到合法响应则彻底丢弃攻击者的伪造帧；2）IGTK 密钥槽隔离与轮换：广播管理帧 `MMIE` 中的 `KeyID` 仅允许取值 `4` 或 `5`，引擎维护双槽位 IGTK 与各自独立的 48 位 `IPN` 抗重放状态，拒绝非 `4`/`5` 槽位、未安装密钥槽或将旧槽位密钥用于已淘汰轮次的帧；3）48 位 `PN`/`IPN` 抗重放与先验真原则：单播 PTK 的 `PN` 与各槽位 IGTK 的 `IPN` 均执行严格单调检查（拒绝 `PN <= LastValidPN`），且必须在 CCM 解密验真或 BIP-CMAC 校验通过后才更新已接受序号，防止攻击者注入伪造高 `PN` 帧锁死合法通信；序号逼近 `0xFFFFFFFFFFFF` 时拒绝继续封装；4）头部掩码与畸形 `MMIE` 防走私：拒绝 `ExtIV=0` 的 CCMP 头、拒绝 `MMIE` 不在帧尾或长度不等于 16 的报文，以及单帧中夹带多个 `MMIE` 元素的解析歧义攻击。

整个模块纯用 C++17 标准库构建，零外部依赖，确保在 macOS 环境下零告警编译；配套自包含单元测试覆盖单播 CCMP 管理帧加解密、广播 BIP-CMAC-128 `MMIE` 校验、伪造明文 Deauth 触发 SA Query 防断连、双槽 IGTK 轮换与 48 位 `PN`/`IPN` 防重放。

## 实现组成

- `include/pmf/pmf_engine.hpp`：可嵌入公共 API、帧结构、状态机与 IGTK 存储接口。
- `src/pmf_crypto.cpp`：自研 AES-128、AES-CMAC-128（BIP-CMAC-128）和 AES-128-CCM。
- `src/pmf_engine.cpp`：小端 MAC 头解析、CCMP AAD/Nonce/PN、MMIE 严格解析、SA Query 状态机和双槽 IGTK 抗重放。
- `tests/pmf_engine_tests.cpp`：无第三方框架的自包含测试，使用已知 AES/CMAC/CCM 向量和按题目字节约定生成的 802.11 参考帧。

输入帧均为不含 FCS 的 MAC MPDU：从 24 字节 MAC 头开始；单播受保护帧包含 8 字节 CCMP 头、密文管理帧体和 8 字节加密 MIC；广播帧以 18 字节 MMIE 结尾。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

当前 macOS Clang 21 使用 `-Wall -Wextra -Wpedantic -Werror` 构建，测试结果为 176 项检查全部通过；同一测试二进制也在 AddressSanitizer + UndefinedBehaviorSanitizer 下通过。

## 状态机使用要点

```cpp
pmf::pmf_session session(peer_mac, local_bssid, ptk,
                          [] { return pmf::system_random_u16(); },
                          pmf::sa_query_config{1000});

pmf::frame_result intercepted = session.handle_frame(plaintext_deauth, now_ms);
if (intercepted.action == pmf::disposition::sa_query_started) {
    // 将 intercepted.outbound 作为已 CCMP 加密的 SA Query Request 发送。
}

pmf::frame_result response = session.handle_frame(encrypted_sa_query_response, now_ms);
if (response.action == pmf::disposition::sa_query_response_matched) {
    // 伪造明文帧被丢弃，现有 PMF 关联保持。
}

pmf::frame_result timeout = session.poll(now_ms + 1000);
if (timeout.action == pmf::disposition::timeout_release_required) {
    session.confirm_release();
    // 宿主此时才允许释放关联。
}
```

广播管理帧使用 `pmf::igtk_store` 安装 KeyID `4`/`5` 的双槽 IGTK。每个槽位维护独立 48 位 IPN；只有 BIP-CMAC 验真成功后才更新已接受序号，伪造高 IPN 不会锁死后续合法帧。
