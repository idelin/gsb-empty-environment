# HID Seos 双向认证与安全报文库（C++17 标准库）

面向企业物理门禁读卡器固件宿主的嵌入式安全模块：提供 HID Seos 风格的
**分散密钥派生 → 双向挑战响应认证 → 会话密钥派生 → SSC 单调安全报文通道**
完整链路。全部密码学原语（AES-128、AES-128-CBC、AES-128-CMAC、
ISO/IEC 7816-4 填充）均为手写实现，**只依赖 C++17 标准库**，无任何第三方
库、无网络依赖，可直接编入固件宿主。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# 端到端演示（宿主 <-> 卡片模拟器，含攻击拦截）
./build/seos_demo
```

CMake 目标：

- `seos`：静态库 `libseos.a`，公开头文件在 `include/seos/`。
- `seos_tests`：零依赖单元测试（自带微型注册框架），由 `ctest` 注册为
  `seos_unit_tests`。当前 28 个用例、1100+ 项断言全部通过。
- `seos_demo`：完整流程与四类攻击拦截的可运行示例。

> macOS 极简工具链环境下，若 `/usr/bin/ar` 是依赖 `xcode-select` 的占位
> shim，`CMakeLists.txt` 会自动改用
> `/Library/Developer/CommandLineTools/usr/bin/ar`。

## 目录结构

```
include/seos/
  core.hpp       Bytes/大端编解码/常量时间比较/安全清零/Result/Status
  aes.hpp        Aes128、CBC、CMAC、ISO 7816-4 填充
  keys.hpp       主密钥 + ADF OID + 8 字节 Diversifier 派生 K_ENC/K_MAC
  handshake.hpp  大端认证载荷编解码、循环移位双向响应、会话密钥/SSC 派生
  channel.hpp    ApduHeader、SecureMessage、SecureChannel（SSC + CMAC + CBC）
  endpoint.hpp   SeosHost（宿主状态机）/ SeosCard（卡片模拟器）
  seos.hpp       一站式 umbrella 头
src/             上述模块实现
tests/           test_aes / test_keys / test_handshake / test_channel /
                 test_state_machine + 自注册测试框架
examples/demo_e2e.cpp
```

## 协议规格（库内固定约定）

### 1. 分散密钥派生

输入：16 字节主密钥 `MK`、ADF OID（1..64 字节）、恰好 8 字节分散因子
`Diversifier`。采用 CMAC 域分离 KDF：

```
K_ENC = AES-CMAC(MK, 0x45 || OID || Diversifier)   # 0x45='E'
K_MAC = AES-CMAC(MK, 0x4D || OID || Diversifier)   # 0x4D='M'
```

OID 与 Diversifier 同时进入两个派生输入，跨 ADF / 跨分散因子必然得到
不同密钥。固定向量回归见 `tests/test_keys.cpp`。

### 2. 双向认证挑战-响应载荷（大端二进制）

`AuthPayload` 线上布局（多字节整数均为大端）：

| 偏移 | 长度 | 字段 |
| --- | --- | --- |
| 0 | 4 | magic `53 45 4F 53`（"SEOS"） |
| 4 | 1 | version = `0x01` |
| 5 | 2 | `oidLength`（大端 u16） |
| 7 | N | ADF OID |
| 7+N | 16 | `Rnd.ICC` |
| +16 | 16 | `Rnd.IFD` |
| +16 | 16 | `K.ICC`（卡片密钥贡献） |
| +16 | 16 | `K.IFD`（读卡器密钥贡献） |
| +16 | 16 | `Resp.ICC`（循环移位后的卡片响应） |
| +16 | 16 | `Resp.IFD`（循环移位后的读卡器响应） |

规范转录：

```
T = "HID-SEOS-MUTUAL-AUTH-TRANSCRIPT-V1" || u16be(oidLen) || OID
    || Rnd.ICC || Rnd.IFD || K.ICC || K.IFD
Resp.ICC = rotl128(AES-CMAC(K_MAC, 0x11 || T), 23)
Resp.IFD = rotl128(AES-CMAC(K_MAC, 0x22 || T), 47)
```

校验顺序（`verifyAuthPayload`）：

1. 载荷 OID 必须等于当前密钥上下文 OID，否则 `CrossAdfRejected`；
2. `Rnd.ICC == Rnd.IFD`（常量时间比较）即判定 Rnd.IFD 原样反射，
   返回 `ReflectionRejected`；
3. 重算两个移位响应并以 `constantTimeEqual` 逐位累积比较，任一不符返回
   `AuthenticationFailed`；
4. 派生会话材料 `M = Rnd.ICC || Rnd.IFD || K.ICC || K.IFD`：

```
KS_ENC     = AES-CMAC(K_ENC, "HID-SEOS-KS-ENC-V1" || M)
KS_MAC     = AES-CMAC(K_MAC, "HID-SEOS-KS-MAC-V1" || M)
SSC(64bit) = be64( AES-CMAC(K_MAC, "HID-SEOS-SSC-V1" || M)[0..8] )
```

`SeosHost::authenticate` 还会把载荷中的 `Rnd.IFD/K.IFD` 与
`beginAuthentication()` 生成的本次挑战绑定，防止跨会话载荷注入。

### 3. 安全报文通道

完整安全帧 = `ApduHeader(4)` + `SecureMessage` 编码。指令头约定
`{CLA=0x80, INS, P1=属性ID, P2=0x00}`，读属性 `INS=0xB0`（READ BINARY）、
写属性 `INS=0xD6`（UPDATE BINARY）；响应头为
`{0x80, INS, 0x90, 0x00}`。

`SecureMessage` 紧凑大端帧：

```
magic "SMS1"(4) | SSC u64be(8) | dataLen u16be | macLen u16be(=16)
| dataObject = IV(16 随机) || AES-128-CBC(KS_ENC, IV, ISO7816-4Pad(明文))
| MAC(16)
```

完整性标签覆盖：

```
MAC = AES-128-CMAC(KS_MAC, SSC(8,BE) || ApduHeader(4) || dataObject)
```

接收处理顺序：SSC 单调检查 → 帧结构检查 → CMAC 常量时间核验
（encrypt-then-MAC）→ CBC 解密 → ISO/IEC 7816-4 去填充。

- 发送侧 `SecureChannel::seal`：SSC 从初始值起**每次严格 +1**。
- 接收侧 `open`：仅接受 `SSC > 已接受最大 SSC`；相同 SSC 为
  `ReplayDetected`，更小为 `SscRollback`；被拒报文不推进计数器。
- 宿主入站边界 `SeosHost::receiveResponseFrame` 把 `MalformedPayload` /
  `MacInvalid` / `PaddingInvalid` 统一映射为同一个 `SecureRejected`
  状态与文案，调用方无法区分 MAC 失败、解密/填充错误或帧畸形，
  消除填充预言机。细粒度状态可经 `openResponseFrameDetailed` 获取。

### 4. 状态机安全阻断矩阵

| 攻击/越权场景 | 阻断位置 | 状态 | 测试 |
| --- | --- | --- | --- |
| Rnd.IFD 被原样反射为 Rnd.ICC | `verifyAuthPayload` / `SeosHost::authenticate` | `ReflectionRejected` | `test_handshake.cpp`、`test_state_machine.cpp` |
| 跨 ADF OID 串用凭证密钥 | OID 绑定 + OID 进入派生与转录 | `CrossAdfRejected` / `AuthenticationFailed` / `MacInvalid` | `test_keys.cpp`、`test_handshake.cpp`、`test_state_machine.cpp` |
| SSC 回退 / 重放旧安全报文 | `SecureChannel::open` 单调检查 | `SscRollback` / `ReplayDetected` | `test_channel.cpp`、`test_state_machine.cpp` |
| 未完成双向认证即读/写凭证 | `SeosHost::protectCommand` | `NotAuthenticated` | `test_state_machine.cpp` |
| MAC 篡改 / 填充错误 / 截断帧 | 通道 + 宿主统一边界 | `MacInvalid`/`PaddingInvalid` → `SecureRejected` | `test_channel.cpp`、`test_state_machine.cpp` |

## API 速览

```cpp
#include "seos/seos.hpp"
using namespace seos;

Bytes mk   = hexDecode("000102030405060708090a0b0c0d0e0f");
Bytes oid  = hexDecode("a000000116");
Bytes div  = hexDecode("0102030405060708");

SeosHost host(mk, oid, div);
SeosCard card(mk, oid, div);

auto challenge = host.beginAuthentication().value();
Bytes authWire = card.createAuthPayload(challenge.rndIfd, challenge.kIfd);
auto session   = host.authenticate(authWire);   // 成功后 state == Authenticated

Bytes readFrame  = host.readAttributeFrame(0x01).value();
auto request     = card.openCommandFrame(readFrame).value();
Bytes respFrame  = card.sealResponseFrame(request, Bytes{/* 属性数据 */});
Bytes credential = host.receiveResponseFrame(respFrame).value();

// 写属性
Bytes writeFrame = host.writeAttributeFrame(0x02, attributeBytes).value();
```

低层接口（`deriveCardKeys`、`encode/decodeAuthPayload`、
`verifyAuthWire`、`SecureChannel`、`encode/decodeSecureMessage`）同样公开，
便于接入真实 APDU 传输层或自定义卡片端。

## 密码学正确性依据

测试内置并逐字节核对公开标准向量：

- FIPS-197 AES-128 加密/解密向量；
- NIST SP 800-38A AES-128-CBC 向量；
- RFC 4493 AES-128-CMAC 全部四组向量（空 / 16 / 40 / 64 字节）；
- ISO/IEC 7816-4 填充在 0..64 字节明文上的往返与非法填充拒绝；
- 128 位循环移位的恒等、逆变换与固定向量。

敏感缓冲使用 `volatile` 写清零；所有标签/响应比较走常量时间累加。

## 备注

本库实现的是任务书定义的、与 HID Seos 思路一致的简化双向认证与安全报文
协议（固定域分离标签、循环移位响应、派生初始 SSC 与帧格式均在本文档中
显式约定），便于宿主集成与离线测试；接入真实 HID Seos 产品时需以厂商
正式协议参数（OID、分散算法、APDU/安全报文格式）替换对应常量与编解码层，
密码学内核与状态机可直接复用。
