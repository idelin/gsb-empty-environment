# Wireless M-Bus 安全模式 5/7 解析、加解密与抗重放引擎（C++17）

面向智能水/电/气表计集中器宿主的可嵌入库，实现 Wireless M-Bus
（EN 13757-4 / OMS v4 安全模式 5 与模式 7）帧解析、AES-128-CBC、
AES-128-CMAC、OMS v4 密钥派生、AFL 认证分片层重组、32 位 MCR 抗重放/
回绕控制、安全模式降级阻断与 KI 密钥版本策略。**仅使用 C++17 标准库，
无任何外部依赖**，在 macOS（Apple Clang 21）下以
`-std=c++17 -Wall -Wextra`（另验证 `-Wpedantic -Wshadow -Werror`）零告警编译，
并附带 21 个自包含测试用例 / 403 项断言。

## 目录结构

```
include/wmbus/
  bytes.hpp       字节缓冲、ByteView、大端编解码、Reader/Writer、常量时间比较、Hex
  types.hpp       Err 错误码、SecurityMode、KeyState、DeviceAddress、Result<T>、SecurityEvent
  aes128.hpp      FIPS-197 AES-128 分组密码 + AES-128-CBC
  cmac.hpp        RFC 4493 / SP 800-38B AES-128-CMAC（含截断 MAC）
  oms.hpp         OMS v4 KDF、模式 5 IV/加解密、模式 7 派生+CMAC+CBC、0x2F2F 标记与填充
  frame.hpp       数据链路层 + AFL(CI=0x90) + 短/长 TPL 帧结构、FCL/CFG 位域、严格解析/构造
  replay.hpp      每设备 MCR 窗口（重复/回退/乱序/0xFFFFFFFF 回绕锁定）
  reassembly.hpp AFL 分片重组器（FID/MF、身份与密钥版本隔离、重叠/超限防护）
  engine.hpp      WmbusEngine 门面：策略表、密钥环、收发流水线、事件审计
src/              上述头文件的实现（types/aes128/cmac/oms/frame/replay/reassembly/engine）
tests/test_wmbus.cpp   自包含单元测试（自带极简测试运行器，无第三方框架）
examples/wmbus_demo.cpp 端到端场景演示，`--selftest` 供 CTest 冒烟
CMakeLists.txt    静态库 wmbus_secure + wmbus_tests + wmbus_demo，注册 CTest
Makefile          不依赖 CMake/ar 的直接编译路径
```

## 构建与测试

CMake 方式（推荐）：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行测试二进制
./build/wmbus_tests
./build/wmbus_demo --selftest
```

Makefile 方式（等价于手动 `clang++ -std=c++17 -Wall -Wextra`）：

```sh
make test     # 编译并运行全部单元测试
make demo     # 编译并运行端到端自检
make          # 仅生成 build/bin/wmbus_tests 与 build/bin/wmbus_demo
```

直接编译（最小命令）：

```sh
clang++ -std=c++17 -Wall -Wextra -Werror -Iinclude \
  tests/test_wmbus.cpp src/*.cpp -o wmbus_tests
./wmbus_tests
```

> macOS 沙箱提示：若 `/usr/bin/ar`、`/usr/bin/ranlib` 是因
> `xcode-select` 无活动开发者目录而报错的 shim，CMakeLists 会自动改用
> `/Library/Developer/CommandLineTools/usr/bin/ar` 与 `ranlib`；Makefile/直接
> 编译路径不经过 `ar`，不受影响。

密码学正确性由公开权威向量锚定，测试内置：FIPS-197 AES-128 向量、
NIST SP 800-38A AES-128-CBC 四分组向量、RFC 4493 全部四个 CMAC 向量
（0/16/40/64 字节，覆盖空消息、整分组与部分分组路径）。开发期另用
LibreSSL `openssl enc` 与 Node/OpenSSL 独立 CMAC 预言机交叉核对了模式 5
密文与 OMS KDF/模式 7 全部输出；30 万次随机/截断/变异帧冲刷在
AddressSanitizer + UndefinedBehaviorSanitizer 下无异常。

## 线协议格式（本库的规范化实现）

多字节整数（FCL、MCR、CFG、KI 中的 u16/u32）统一按**大端**序列化；
`M-field`、`A-field` 与 `KI` 的两个字节保持线上原始字节序。

```
偏移  长度  字段
0     1    L-field：L 之后全部字节数（整帧长度 = 1 + L，且 L ≥ 9）
1     1    C-field
2     2    M-field（厂商码原始 2 字节）
4     6    A-field：A[0..3] 设备号(原始线序)、A[4] 版本、A[5] 设备类型
10    1    CI = 0x90 表示 AFL；否则此处即 TPL 的 CI（无 AFL 帧）
--- AFL（CI=0x90）---
11    1    AFLL：AFLL 字节之后的 AFL 内容长度
12    2    FCL（大端位域，见下）
?     2    KI（KLD=1 时）：[KeyID, KeyVersion]
?     4    MCR（MCRD=1 时）：32 位消息计数器，大端
?     8    MAC：AES-128-CMAC 截断标签（模式 7）
--- TPL ---
?     1    TPL CI（0x7A 短头 / 0x7B 长头标记，其它值也按 5 字节 TPL 解析）
?     1    ACC 存取号
?     1    Status
?     2    Configuration Field（大端 u16：高 8 位=安全模式 0/5/7，低 8 位=N 加密块数）
?     N*16 加密应用层（模式 5/7）；模式 0 为明文应用载荷（N=0）
```

FCL 位定义（`include/wmbus/frame.hpp`）：

| 位 | 掩码 | 含义 |
|----|------|------|
| 15 | `0x8000` | MF More Fragments（后续还有分片） |
| 14 | `0x4000` | MCLD 控制位（解析并保留） |
| 13 | `0x2000` | MLD MAC 长度设计位（0 = 8 字节截断 MAC） |
| 12 | `0x1000` | KLD：存在 2 字节 KI |
| 11 | `0x0800` | MCRD：存在 4 字节 MCR |
| 10..0 | `0x07FF` | FID：分片序号（0..2047，从 0 连续） |

长度闭合校验：`整帧 == 1+L`；`AFLL == 2 + 2*KLD + 4*MCRD + 8`；
模式 5/7 下 `实际载荷长度 == N*16`，且等于缓冲剩余长度。任一不匹配返回
`BadLField / BadAflLength / BadConfigField / LengthMismatch / AflMissingMac`。

## 密码学流程

- **模式 5**：`IV = M-field(2) || A-field(6) || ACC(1) || 0x00×7`（16 字节）；
  明文应用载荷前导 `0x2F 0x2F` 标记，按 PKCS#7 补齐到 16 字节倍数，
  以主密钥做 AES-128-CBC；解密后先去填充再核验 `2F2F`，失败分别返回
  `BadPadding / BadMarker`。
- **模式 7 KDF（OMS v4）**：对每帧用主密钥做两次 AES-128-CMAC：
  - `K_enc = CMAC(MK, 0x00 || MCR_be32 || DeviceID(A[0..3]) || M-field)`
  - `K_mac = CMAC(MK, 0x01 || MCR_be32 || DeviceID(A[0..3]) || M-field)`
  - 派生输入固定 11 字节；MCR 使用 AFL 中同一组大端字节。
- **模式 7 认证/加密**：先对**完整加密应用层**（N*16 密文）用 `K_mac`
  计算 CMAC，取前 8 字节作为 AFL MAC，接收端常量时间比对（`BadMac` 时
  不触碰任何重放/重组状态）；随后以**全零 IV** 和 `K_enc` 做
  AES-128-CBC，同样校验 PKCS#7 填充与 `0x2F2F` 标记。

## 安全不变量与实现位置

1. **防模式降级**：`WmbusEngine::registerMeter(addr, SecurityMode::Mode7)`
   注册强制模式 7。`receive()` 对模式 0 明文、模式 5 无 AFL MAC、
   或模式 7 但缺少完整 AFL MAC/KI/MCR 的帧一律返回 `ModeDowngrade` /
   `MissingAuthentication` / `AflMissingMac`，并发出 `EventKind::ModeDowngrade`
   审计事件；这些帧不更新 MCR 窗口。`SecurityMode::Mode5` 策略则允许
   模式 5 与更强的模式 7，但拒绝模式 0。
2. **MCR 抗重放/回绕**：`McrWindow`（`include/wmbus/replay.hpp`）按设备
   独立维护最高已认证 MCR 与 64 位近期位图（默认 32 个乱序槽位）。
   仅在 CMAC 验真 + 解密成功后调用 `admit()`：重复 → `McrDuplicate`，
   超出窗口的回退 → `McrRollback`，接受 `0xFFFFFFFF` 后自动锁定，
   任何回绕复用 → `McrWrapLocked`；`rekey()`/`provisionKey()` 更换
   KeyVersion 时 `reset()` 重新配对。拒绝路径不修改窗口。
3. **AFL 分片隔离重组**：`FragmentReassembler`（`include/wmbus/reassembly.hpp`）
   以 `M||A||KeyID||KeyVersion` 为组键；要求 FID 从 0 连续、MF 正确、
   身份与密钥版本一致；重复槽位/偏移重叠 → `FragmentOverlap`，跳号 →
   `FragmentSequenceGap`，超 `maxTotalBytes`(默认 1 MiB)/`maxFragments`
   (默认 1024) → `FragmentTooLarge`。所有分片必须先通过模式 7 MAC 与
   MCR 检查才进入重组器，校验在写缓存之前完成，因此坏分片不可能覆盖
   已认证缓存。
4. **边界与对齐**：见上文长度闭合；截断帧、AFLL 谎报、CFG 块数与缓冲
   不符、填充篡改、`2F2F` 失败均被拦截（测试
   `length_and_boundary_defenses`、`padding_and_2f2f_marker`）。
5. **KI 密钥版本**：`provisionKey(addr, keyId, keyVersion, key16, state)`
   维护密钥环；`receive()` 按 AFL 的 `[KeyID,KeyVersion]` 解析，
   未配置 → `UnknownKeyVersion`，`Revoked` → `KeyRevoked`，
   `Inactive` → `KeyInactive`，并发出 `KeyVersionRejected` 事件；
   `revokeKey()` / `rekey()` 可吊销或换版并重置计数器与分片缓存。

所有安全拒绝都会计入 `rejectedFrameCount()` 并保留在 `engine.events()`，
也可通过 `setEventSink()` 接入集中器的日志/SIEM。

## 典型用法

```cpp
#include "wmbus/engine.hpp"
using namespace wmbus;

WmbusEngine engine;                 // 可传入 ReassemblyLimits 调整分片上限
DeviceAddress meter;                // 填充 M(2) 与 A(6) 原始字节
meter.m = {0x2d, 0x2c};
meter.a = {0x78, 0x56, 0x34, 0x12, 0x16, 0x01};

engine.setEventSink([](const SecurityEvent& e){ /* 审计上报 */ });
engine.registerMeter(meter, SecurityMode::Mode7);
Bytes mk = fromHex("0123456789abcdef0123456789abcdef");
engine.provisionKey(meter, /*keyId=*/1, /*keyVersion=*/1, mk);

// 下行：远程关阀指令（模式 7，自动 MCR、当前密钥、单帧）
Bytes closeValve = fromHex("0f010000000102");
Result<Bytes> frame = engine.seal(meter, ByteView(closeValve));
radioSend(*frame);

// 上行：表计上报帧进入同一引擎
Result<WmbusEngine::ReceiveOutcome> out = engine.receive(ByteView(rxBytes));
if (out) {
    // out->message 为验真、解密、（必要时）重组后的应用载荷
    handleMeterPayload(out->message);
} else {
    // out.error() 给出具体防御原因；engine.events() 含审计事件
}

// 大报文自动分片（每片 20 字节明文，连续 FID/MF，逐片独立 MCR+MAC）
auto frames = engine.sealFragmented(meter, ByteView(largeCommand), 20);
```

更底层的 `parseFrame/buildFrame` 与 `sealMode5/openMode5/
sealMode7/openMode7/deriveMode7Keys` 可用于自定义传输或测试向量对接；
`examples/wmbus_demo.cpp` 演示了模式 7 端到端、重放拦截、模式 0/5 降级
阻断、分片重组与密钥吊销的完整脚本。

## 测试覆盖

`tests/test_wmbus.cpp` 中 21 个用例对应任务要求的全部场景：

- AES/CMAC 标准向量、Hex 编解码、填充与 `2F2F` 标记；
- 模式 5 已知向量（含与 LibreSSL 一致的密文）、完整线帧钉值、引擎端到端；
- OMS KDF 钉值/确定性/输入敏感性、模式 7 篡改（密文/MAC/MCR/密钥/长度）；
- 硬编码模式 7 完整帧经 `parseFrame + WmbusEngine::receive` 全链路；
- MCR 窗口单元（重复/乱序/回退/小窗口/回绕）与引擎重放序列、
  `0xFFFFFFFF` 回绕锁定 + `rekey` 恢复；
- 模式 0 / 模式 5 / 无 AFL 的模式 7 / 截断 MAC 四类降级阻断与事件计数，
  以及 Mode5 策略设备的放行边界；
- KI 未知/吊销/未激活/未知设备；
- 引擎分片端到端（5 片）、坏分片 MAC 不污染缓存、重组器畸形分片
  （缺口/重复/重叠/乱序起点/空块/身份隔离/总长与片数上限）；
- L/AFLL/CFG/缓冲长度边界与构造器校验；事件 sink 与统计。

## 范围说明

本库聚焦题述安全子层及其帧封装，不实现无线物理层、CRC 校验与完整
EN 13757-3 应用层数据记录解析；帧中 FCL/CFG 的位排布与多字节端序按
任务书定义并在本文件显式固定，收发双方使用同一实现即可互操作。
