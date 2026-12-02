# knx_firewall

零第三方依赖的 C++17 楼宇工业协议防火墙核验库：离线校验
KNXnet/IP Secure Wrapper（Service Type `0x0950`，ISO 22510）报文，
并对解密后的 cEMI L_Data 帧做结构与授权核验。

它针对题目描述的三类失效模式提供纵深防御：

1. **外层头部未完整纳入 CCM 关联数据** —— 库将完整 22 字节外层头
   （6 字节 KNXnet/IP 头 + Session ID + Sequence ID + Serial Number +
   Message Tag）作为 CCM Associated Data 传给调用方注入的
   AES-128-CCM 验签解密回调；Nonce 按 ISO 22510 规则拼接。
2. **未按设备隔离 48 位防重放窗口** —— `ReplayGuard` 以
   `(SessionID, SerialNumber)` 为键维护 48 位单调高水位与时钟漂移
   容差窗口，阻断旧序号重放、`0xFFFFFFFFFFFF` 饱和/回绕与跨会话复用。
3. **解密后直接放行内层 cEMI** —— 库严格解码 Message Code、变长
   Additional Information TLV 链、Control Field 1/2、源物理地址、
   目标 16 位组地址与 NPDU 长度，拦截 TLV 越界截断；再对照注入的
   组密钥表与 ACL 映射核验发送方对目标组地址的写权限与数据安全级别，
   拒绝跨区写入（如被攻陷的普通照明网关向消防联动组注入）。

库本身**不实现、也不链接任何密码学算法**：AES-128-CCM 的验签解密由
调用方通过 `knxfw::CcmVerifyDecryptCallback` 注入（可对接 OpenSSL、
自有 AES 或硬件加速）。测试套件自带一份仅用于测试的 AES-128-CCM
预言机（已通过 FIPS-197 AES 已知答案与 RFC 3610 Packet Vector #1
逐字节比对）。

## 目录结构

```
include/knx_firewall/
  common.hpp            ByteView、大端编解码、ErrorCode
  secure_wrapper.hpp    0x0950 解析、Nonce/AAD 契约、CCM 回调、ReplayGuard
  cemi.hpp              cEMI L_Data 与 TLV 链解析、KNX 地址编码
  policy.hpp            组密钥表、ACL 规则、SecurityLevel、SecurityPolicy
  firewall.hpp          KnxFirewall 全流程门面与 InspectionReport
  knx_firewall.hpp      总括头
src/                    上述模块的实现（C++17 标准库）
tests/
  test_framework.hpp    极简注册式测试框架
  support/aes128_ccm.* 测试用 AES-128 + AES-CCM（RFC 3610）
  support/frame_builder.* 合法 KNX/cEMI/Secure Wrapper 帧构造器
  test_*.cpp            17 个测试用例（含 5 个规定场景）
  CMakeLists.txt
CMakeLists.txt          静态库 knx_firewall + 测试可执行文件 + ctest
```

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（Apple Clang / GCC / Clang）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行
./build/tests/knx_firewall_tests
```

无任何第三方依赖、无需网络。macOS 上若 `/usr/bin/ar` 是失效的
xcode-select 桩，根 `CMakeLists.txt` 会自动优先使用
`/Library/Developer/CommandLineTools/usr/bin/ar`。

## 线格式与密码学拼装

Secure Wrapper 字节布局（大端）：

| 偏移 | 长度 | 字段 |
| --- | --- | --- |
| 0 | 6 | KNXnet/IP 头：Header Length `0x06`、Version `0x10`、Service Type `0x0950`、Total Length（须等于缓冲长度） |
| 6 | 2 | Session ID |
| 8 | 6 | 48 位 Sequence Identifier |
| 14 | 6 | 48 位 Serial Number（设备序列号原始字节） |
| 20 | 2 | Message Tag |
| 22 | n | 加密帧体（内层 cEMI） |
| 末 16 | 16 | AES-128-CCM MIC |

- **Associated Data**：偏移 `[0,22)` 的完整外层头（`kOuterHeaderSize = 22`）。
- **Nonce**：`Sequence(6) ‖ Serial(6) ‖ Message Tag(2)`，共 14 字节
  （`kIso22510NonceSize = 14`）。

> 关于任务书中“13 字节 Nonce”的说明：题目指定的三个标识符宽度之和为
> 6+6+2 = 14 字节；ISO 22510 / KNX Secure Wrapper 的实际约定（以及
> Wireshark KNX 解析器 `decrypt_secure_wrapper` 以 `nonce_length = 14`
> 调用 CCM 例程、对应 CCM 长度域 L=1）正是该 14 字节拼接。本库遵循
> 规范性的字段组合；CCM 的具体 Nonce 长度/参数由注入回调的实现负责，
> 测试预言机同时支持 14 字节（L=1，KNX 风格）与标准 13 字节（L=2）。

## 快速使用

```cpp
#include "knx_firewall/knx_firewall.hpp"

// 1) 注入调用方自己的 AES-128-CCM 验签解密（密钥由调用方管理）。
knxfw::CcmVerifyDecryptCallback ccm =
    [&sessionKey](const knxfw::CcmVerificationRequest& req,
                  knxfw::ByteVector& plaintext) -> bool {
        return my_aes128_ccm_verify_decrypt(
            sessionKey, req.nonce, req.associatedData,
            req.ciphertext, req.mac, plaintext);
    };

// 2) 注入组密钥与 ACL：照明网关 1.1.1/序列号 ... 仅可写主组 1 区域。
knxfw::SecurityPolicy policy;
policy.addGroupKey({0x1901, fireGroupKey,
                    knxfw::SecurityLevel::Encrypted, "fire zone key"});
knxfw::AclRule lightingRule;
lightingRule.serial        = 0x001122334455ULL;
lightingRule.sourceAddress = 0x1101;          // 1.1.1
lightingRule.groupAddress  = 0x0800;          // 主组 1
lightingRule.groupMask     = 0xF800;           // 按 5 位主组/区域匹配
lightingRule.allowWrite    = true;
lightingRule.minSecurityLevel = knxfw::SecurityLevel::Encrypted;
lightingRule.zoneName      = "lighting zone 1/*/*";
policy.addAclRule(lightingRule);

// 3) 离线核验一帧抓包。
knxfw::KnxFirewall firewall(ccm, std::move(policy), /*window=*/16);
knxfw::InspectionReport report = firewall.inspect(capturedFrame);

if (!report.ok()) {
    // report.error 为 ErrorCode：CcmAuthenticationFailed / ReplayDetected /
    // SequenceSaturated / CemiAdditionalInfoTruncated / AclDenied / ...
    rejectFrame(report.error, report.errorDetail);
} else {
    // report.cemi.sourceAddress / destinationAddress / additionalInfo ...
    accept(report.cemi, report.decision);
}
```

也可以分层使用：`knxfw::parseSecureWrapper()` 只做结构解码；
`knxfw::verifySecureWrapper()` 串联 CCM 回调与 `ReplayGuard`；
`knxfw::parseCemiFrame()` 单独解码 cEMI；`knxfw::SecurityPolicy::authorize()`
单独做策略判定。

## 测试覆盖（`ctest`）

规定的五个验证场景均有对应端到端用例：

- `SCENARIO_1_legal_tunnel_unwrap` —— 合法隧道解封，逐字段核对头部、
  Session/Sequence/Serial/Tag、Nonce/AAD 拼装与 cEMI 解码。
- `SCENARIO_2_replay_and_saturation_blocked` —— 旧序号/精确重放阻断、
  漂移窗口乱序容忍、`0xFFFFFFFFFFFF` 饱和与回绕阻断、跨会话/跨设备
  复合键隔离。
- `SCENARIO_3_ccm_associated_data_tamper_blocked` —— 篡改 AAD 各区域
  （Session/Sequence/Serial/Tag）、密文或 MIC 均返回
  `CcmAuthenticationFailed`；加密失败不污染重放窗口。
- `SCENARIO_4_cemi_additional_info_tlv_out_of_bounds_blocked` —— TLV
  长度越界、链尾残字节、AddInfoLength 越界、NPDU 截断、保留位篡改，
  以及畸形 cEMI 经合法安全隧道后仍被拦截。
- `SCENARIO_5_cross_group_unauthorized_injection_blocked` —— 持合法
  加密材料的照明网关向消防组 `3/1/1`（`0x1901`）注入被 `AclDenied`；
  照明组与授权消防控制器正常放行；安全级别与只读规则单测。

另有 AES-128 FIPS-197 已知答案、RFC 3610 向量 #1、13/14 字节 Nonce
CCM 往返与篡改检测、外层头部畸形拒绝、回调缺失失败闭合、
`ReplayGuard` 窗口语义等共 17 个用例。

## 设计说明与边界

- **失败闭合**：结构错误、CCM 失败、重放/饱和、cEMI 越界、ACL 拒绝
  均返回明确 `ErrorCode`；CCM 回调抛异常也按完整性失败处理。
- **重放状态提交时机**：CCM 验签通过后才进入 `ReplayGuard`；只有
  序号检查通过才提交窗口，伪造帧不会污染状态。
- **线程模型**：`ReplayGuard`/`KnxFirewall` 非线程安全，适合单线程
  防火墙管线或 externally synchronized 的每会话实例。
- **密钥边界**：库只接收回调与策略中的组密钥元数据，不接触外层会话
  密钥；部署方需保证回调使用正确的 Session Key，并自行完成 KNX Secure
  会话建立/密钥派生（不在本库范围）。
