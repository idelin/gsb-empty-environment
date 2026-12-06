# P25 Security Library

纯标准库 C++17 实现的 APCO Project 25（P25）空口加密同步与链路层认证（LLA）安全库。库不依赖 OpenSSL、Boost 或第三方测试框架，可通过 CMake 作为静态库嵌入 P25 基站/移动台通信栈。

实现范围对应任务要求中的 TIA-102.AAAB 加密同步与 TIA-102.AACA/AACE 风格 LLA 质询响应：

- 解析 12 位 NAC、8 位 ALGID、16 位 KID 和 72 位 MI。
- 强策略仅接受 `ALGID=0x84`（AES-256），拒绝 `0x80` 明文降级及其他算法标识。
- 实现多项式 `x^64 + x^62 + x^46 + x^38 + x^27 + x^15 + 1` 的 64 位 LFSR 与逐超帧 MI 滚动。
- 将 72 位 MI 左对齐补零为 128 位 IV，驱动 AES-256-OFB；丢弃第一个前导 AES 输出块。
- 内置 FIPS 已知向量校验的 AES-128/AES-256 块密码、AES-128-CBC-MAC 和 32 位 `RES1` 派生。
- 提供按 `(Unit ID, NAC)` 隔离的 LLA 状态机、已用 RS 集合、待应答挑战、常量时间响应比较和旧 RS 重放拦截。
- 提供 MI 单调滚动追踪、当前周期重复识别、允许缺口内同步推进、旧 MI 重放拦截和 LFSR 失步篡改拒绝。

## 目录结构

```text
include/p25_security/
  common.hpp            基础类型、大端编解码、十六进制与常量时间比较
  bits.hpp              MSB-first 位流读写
  aes.hpp               AES-128/256、CBC-MAC、AES-256-OFB
  lfsr.hpp              64 位本原多项式 LFSR 与 72 位 MI 滚动
  frame.hpp             HDU/LDU2 逻辑字段、NID、ALGID 策略
  sync.hpp              MI 超帧同步/重放/失步追踪
  lla.hpp               RS/RES1 与 LLA 质询响应状态机
  security_context.hpp  (Unit ID, NAC) 聚合会话上下文
src/                    对应实现
tests/                  零依赖单元测试
CMakeLists.txt          静态库与 CTest 配置
```

## 线格式约定

P25 真实空口帧包含帧同步、NID/BCH、Golay/RS/Trellis/交织等 FEC 与语音位映射。本库处理已经过 FEC 解码和去交织后的逻辑同步字段，不实现射频解调或 AMBE/IMBE 语音编解码。

库提供两种可测试、可直接接入解码后缓冲区的逻辑布局：

1. 任务定义的紧凑字段块 `parse_hdu_sync` / `encode_task_packed_sync`，MSB-first 排列：

   ```text
   NAC(12) | ALGID(8) | KID(16) | MI(72) | reserved(4)
   ```

   总长度 14 字节。该布局用于 HDU 逻辑同步字和库内部集成测试。

2. 公开 P25 Encryption Sync 常见的 12 字节八元组顺序 `parse_ldu2_es` / `encode_ess_octets`：

   ```text
   MI[0..8](72) | ALGID(8) | KID[0..1](16, big-endian)
   ```

   LDU2 的 NAC 来自帧 NID；NID 中的 16 位逻辑字为 `(NAC << 4) | DUID`，可使用 `decode_nid_message` / `encode_nid_message` 处理。

## 密码与同步语义

### AES-256-OFB

`Mi` 为 9 字节大端 MI。IV 构造为：

```text
IV = MI[0] || MI[1] || ... || MI[8] || 0x00 || ... || 0x00
```

即 72 位 MI 左对齐放入 128 位 IV，剩余 7 字节补零。默认先计算并丢弃一个前导输出块：

```text
W0 = AES-256-Encrypt(K_256, IV)   # 丢弃
K0 = AES-256-Encrypt(K_256, W0)   # 第一个可用密钥流块
K1 = AES-256-Encrypt(K_256, K0)
...
```

OFB 加解密使用同一密钥流异或，因此 `aes256_ofb_crypt` 对加密和解密对称。`Aes256OfbStream` 也支持分块流式生成密钥流。

### LFSR 与 MI 滚动

指定多项式的低次项掩码为：

```text
0x4000404008008001
= x^62 + x^46 + x^38 + x^27 + x^15 + 1
```

`Lfsr64::next_state` 将 64 位状态视为 `x^0 ... x^63` 的系数，左移一位后在最高位为 1 时异或该掩码，等价于在模给定本原多项式下乘以 `x`。非零状态不会进入零状态。

`MiRoller` 默认把 9 字节 MI 的前 8 字节作为 64 位 LFSR 状态，第 9 字节保持不变；也可选择 `MiLfsrWindow::Last64Bits`，把后 8 字节作为 LFSR 状态。接收端应与发送端约定同一窗口；`MiSyncTracker` 使用同一滚动函数校验观察到的 MI 序列。

### LLA RES1

`compute_res1` 使用 16 字节 AES-128 LLA 密钥对规范化上下文消息执行 AES-128-CBC-MAC（固定编码后零填充到 16 字节边界），并取 MAC 前 4 字节大端作为 32 位 `RES1`。认证数据绑定：

```text
domain(13 bytes) || Unit ID(24-bit, big-endian) || NAC(16-bit field, 12 valid bits) || RS(80 bits)
```

把 Unit ID 和 NAC 纳入 MAC 可防止同一 RS/RES1 跨 NAC 或跨 Unit 重放。响应比较使用常量时间字节比较。

`LlaStateMachine` 对每个 `(Unit ID, NAC)` 维护：

- 已预置的 AES-128 认证密钥；
- 当前待应答 RS；
- 已成功消费的 RS 集合。

同一 RS 第二次验证返回 `Error::ChallengeReplay`；错误 RES1 返回 `Error::BadResponse`；未预置主体返回 `Error::UnknownPrincipal`。

## 构建与测试

要求 CMake 3.16+ 和支持 C++17 的编译器。

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接运行：

```bash
./build/p25_tests
```

测试使用内置极简断言宏，不依赖 GoogleTest。覆盖内容包括：

- AES-128/AES-256 FIPS 已知答案向量、AES-128-CBC-MAC 单块向量和 OFB 前导块丢弃；
- LFSR 多项式掩码、固定步进向量、万次非零推进和 72 位 MI 窗口滚动；
- HDU 紧凑字段块与 LDU2 ESS 的编解码往返、NID 解码和短缓冲区错误；
- `0x80` 明文降级、`0x85/0x89` 等非强策略算法拒绝；
- HDU/LDU2 同一 MI 当前周期、LFSR 下一超帧自动推进、密钥流变化和加解密往返；
- 旧 MI 重放、单比特 MI 篡改失步、跨 NAC 串用和明文 ALGID 注入；
- LLA 正确 RES1、错误响应、旧 RS 重放、旧挑战迟到、跨 NAC 上下文不匹配和未知主体。

在本仓库的 macOS 命令行环境中，CMake 会在 Apple 平台从 `CMAKE_CXX_COMPILER` 的真实路径回退选择配套 `ar`/`ranlib`，避免系统 `xcode-select` 指向缺失 Xcode 时归档垫片失败。

## 作为子目录嵌入

```cmake
add_subdirectory(third_party/p25_security)
target_link_libraries(base_station PRIVATE p25::security)
```

作为子目录引入时默认关闭测试；独立构建本仓库时默认开启 `P25_SECURITY_BUILD_TESTS`。安装目标也提供 `p25_security` 静态库和 `include/p25_security` 头文件。

## 使用示例

```cpp
#include "p25_security/security_context.hpp"

using namespace p25sec;

Aes256Key voice_key = load_secure_voice_key();
Aes128Key lla_key = load_lla_key();
P25SecurityContext context(voice_key);

const PrincipalKey unit{0x000123, 0x0ABC};
context.provision_lla_key(unit, lla_key);

CryptoDescriptor hdu{};
hdu.nac = unit.nac;
hdu.algid = kAlgidAes256;
hdu.kid = 0x0007;
hdu.mi = mi_from_secure_sync();

if (context.start_hdu_session(unit, hdu) != Error::Ok) {
    reject_invalid_hdu();
}

SyncReport report = context.ingest_sync_frame(unit, ldu2_descriptor);
if (report.outcome == SyncOutcome::Rejected) {
    reject_frame(report.error);
}

Bytes ciphertext = context.encrypt_current_superframe(unit, voice_payload);

Rs rs = generate_80_bit_random_seed();
if (context.lla().issue_challenge(unit, rs) == Error::Ok) {
    const uint32_t res1 = compute_res1(lla_key, unit.unit_id, unit.nac, rs);
    LlaVerification auth = context.lla().verify_response(unit, rs, res1);
    if (!auth.accepted) {
        reject_authentication(auth.error);
    }
}
```

## 集成边界

- 密钥供给、KID 到密钥的映射、持久化重放缓存、射频 FEC 和实际 P25 消息时序由宿主通信栈负责。
- 当前重放历史为进程内状态；重启后的严格防重放需要宿主将已消费 RS/MI 高水位或历史持久化。
- 本库提供密码原语和协议状态校验，不替代完整 TIA-102 一致性测试、FIPS/CMVP 认证或密钥管理系统。
