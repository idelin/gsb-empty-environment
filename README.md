# ISA100.11a (IEC 62734) 安全帧引擎（C++17）

面向工业无线网关宿主嵌入的 ISA100.11a 数据链路层 / 传输层安全帧引擎。
零第三方依赖，仅使用 C++17 标准库，AES-128 与 CCM* 全部自行实现，
并随 CMake 工程交付覆盖密码学向量、密钥角色隔离与抗重放场景的单元测试。

## 需求覆盖

| 任务要求 | 实现位置 | 测试 |
| --- | --- | --- |
| 纯标准库 AES-128-CCM* | `src/aes128.cpp`、`src/ccm_star.cpp` | `test_aes.cpp`、`test_ccm.cpp` |
| DL/TL 辅助安全头（Security Control / Key ID Mode / Key Index） | `include/isa100/security_header.hpp`、`src/security_header.cpp` | `test_security_header.cpp` |
| 13 字节 Nonce：EUI-64 + 40bit ASN / TL 32bit 计数器 | `src/nonce.cpp`、`src/wire_codec.cpp` | `test_nonce.cpp` |
| MIC-32/64/128 与仅认证 / 加密认证组合 | `security_level_info()`、`ccm_star_seal/open()` | `test_ccm.cpp`、`test_wire_engine.cpp` |
| Join / Master / Session Key 角色隔离 | `include/isa100/keys.hpp`、`src/frame_engine.cpp` | `test_keys.cpp`、`test_wire_engine.cpp` |
| 基于 ASN 的对等滑动窗口 + Nonce 去重 | `include/isa100/replay_window.hpp` | `test_replay.cpp`、`test_wire_engine.cpp` |
| MIC 长度降级拦截 | 策略最小 MIC 位宽 + 安全等级解析 | `engine_blocks_mic_length_downgrade_attacks` |
| Nonce 复用拦截 | `NonceCache`（跨 DL/TL 共享） | `engine_replay_window_and_nonce_cache_block_replays`、`engine_cross_layer_nonce_reuse_is_blocked` |
| 跨子网注入 / 短地址绑定 | `PeerContract` 身份绑定校验 | `engine_blocks_cross_subnet_and_short_address_injection` |
| 长度越界 / 尾随明文走私 | 长度前缀边界 + 严格分段解析 | `engine_blocks_trailing_plaintext_and_length_violations` |
| CMake 单元测试 | `CMakeLists.txt`、`tests/` | `ctest` 两个测试目标 |

## 构建与测试

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/isa100_demo        # 端到端阀门控制 + 七类攻击拦截演示
```

测试为自带的轻量注册式框架（`tests/test_framework.hpp`），不依赖 GoogleTest。
共 44 个用例；`isa100_tests` 与 `isa100_demo` 均注册为 CTest 用例。

可选的严格 / sanitizer 验证（已在本机 AppleClang 21 下通过）：

```bash
cmake -S . -B build-san -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -Wshadow -Werror" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-san -j
ASAN_OPTIONS=detect_leaks=0 ./build-san/isa100_tests
```

无头 macOS 环境下 `/usr/bin/ar` 的 xcode shim 可能因无法选择开发者目录而失败；
`CMakeLists.txt` 会在存在 `/Library/Developer/CommandLineTools/usr/bin/ar` 时
自动改用真实工具链归档器，普通 macOS / Linux 环境不受影响。

## 目录结构

```
include/isa100/
  types.hpp            # Span(C++17)、Status/Result、大端编解码、常量时间比较
  protocol.hpp         # Layer(DL/TL)、FrameClass
  aes128.hpp          # FIPS-197 AES-128 前向密码（密钥扩展 + 10 轮）
  ccm_star.hpp        # RFC 3610 / 802.15.4 CCM*（L=2，13B nonce，M=4/8/16）
  nonce.hpp           # NonceContext、13B Nonce 与 5B 时序块
  security_header.hpp # Security Control / KeyIdMode / AuxSecurityHeader 编解码
  keys.hpp             # KeyRole、KeyCredential、Role-aware KeyStore
  replay_window.hpp   # ASN 滑动位图窗口 + 有界 NonceCache
  wire_codec.hpp       # 参考帧封装（长度前缀 + DL/TL 核心头 + ASH）
  frame_engine.hpp     # FrameEngine / SecurityPolicy / PeerContract / PeerRegistry
  isa100.hpp           # 统一头文件
src/                   # 上述模块实现
tests/                 # 单元测试 + ccm_known_vectors.hpp（独立预言机向量）
examples/gateway_demo.cpp
tools/gen_ccm_vectors.js  # 可选：用 Node/OpenSSL 重新生成 CCM 向量头
```

## 线框与 Nonce 契约

引擎自带一个自描述的参考帧封装（宿主也可直接使用底层 `ccm_star_*` 对接自有帧格式）。
所有多字节整数均为大端：

```
偏移  长度  字段
0     2    frame_length（整帧总长度，含本字段）
2     1    format_version = 0x10
3     1    meta：高 4 位 Layer（0=DL,1=TL），低 4 位 FrameClass
4     2    subnet_id
6     2    source_short（16 位短地址）
8     8    source EUI-64（线序）
16    5    timing：DL = 40bit ASN；TL = 0x54 标记 + 32bit 时间计数器
21    可变  Auxiliary Security Header
可变  可变  受保护载荷（仅认证等级时为明文）
末尾  M     MIC（M = 4/8/16）
```

13 字节 CCM* Nonce 为 `EUI-64[8] || timing[5]`，与 IEC 62734 / IEEE 802.15.4
CCM* 的“源地址 + 计数器”约定一致。16 位短地址与子网 ID 位于被 MIC 覆盖的
核心头（CCM* AAD）中，并与 `PeerContract` 的 EUI↔短地址↔子网绑定关系一起强制校验；
核心头、Auxiliary Security Header 与长度字段全部纳入 AAD，任何字节篡改都会导致
MIC 失败或身份策略拒绝。DL 与 TL 使用各自独立的滑动窗口，共享精确 Nonce 缓存，
因此跨层 Nonce 碰撞（例如 DL ASN 最高字节恰为 `0x54`）也会被拦截。

Security Control 低 3 位为安全等级（1=MIC-32、2=MIC-64、3=MIC-128、
5/6/7=Enc+MIC-32/64/128），第 3–4 位为 Key ID Mode
（0=隐式、1=Key Index、2=4B Key Source+Index、3=8B Key Source+Index）。

## 密钥角色与最小权限

`FrameClass -> 唯一允许的 KeyRole` 由 `required_key_role()` 强制：

- `JoinRequest/JoinResponse` → `JoinKey`（仅入网流程）
- `KeyManagement` → `MasterKey`（仅密钥分发/更新）
- `SessionData/ControlCommand` → `SessionKey`（含阀门控制）

封帧时 `seal_wire()` 直接校验凭证角色，Join/Master Key 无法签发控制帧；
收帧时先按帧类别解析所需角色，再按 ASH 的 Key ID 查钥：若 Key ID 命中的凭证
角色不符，返回 `KeyRoleViolation`（即使攻击者用 Join Key 算出了合法 MIC）；
若 ASH 声称 Session Key 索引却用 Join Key 签名，则 MIC 校验返回 `MicInvalid`。
控制帧默认策略要求 `EncMic128`，可通过 `SecurityPolicy` 调整。

## 抗重放与输入校验

- `ReplayWindow(width=64)`：以最高已接受序号为高水位的位图滑动窗口，
  支持窗口内乱序到达、重复序号（`Duplicate`）与过旧序号（`TooOld`）判定。
- `NonceCache(capacity=512)`：每对等节点有界 LRU 精确 Nonce 去重。
- 收帧顺序：边界/长度校验 → 头解析 → ASH 解析 → MIC 长度策略（防降级）→
  对等节点/子网/短地址绑定 → 密钥角色解析 → CCM* 认证（常量时间比较）→
  Nonce 缓存 → 窗口提交。认证失败不会污染窗口状态。
- 长度校验覆盖：短于长度字段、声明长度小于最小头、超过 `max_frame_bytes`、
  实际缓冲短于声明长度（截断）、实际缓冲长于声明长度（尾随明文走私）、
  MIC 被截断等，分别返回明确的 `ErrorCode`。

## 宿主嵌入示例

```cpp
#include "isa100/isa100.hpp"
using namespace isa100;

FrameEngine engine;
std::array<Byte, 16> session_key_bytes = {/* 16 字节会话密钥 */};
engine.key_store().add(KeyCredential::session_key(
    3, session_key_bytes, "gateway-session"));

PeerContract peer(/*eui64=*/0x0200000000000001ULL, /*short=*/0x1234,
                  /*subnet=*/0x000A, /*window=*/64, /*nonces=*/512);
peer.min_mic_bits = 128;
engine.peer_registry().upsert(std::move(peer));

NonceContext ctx;
ctx.eui64 = u64_to_eui64(0x0200000000000001ULL);
ctx.source_short = 0x1234;
ctx.subnet_id = 0x000A;
ctx.asn = current_asn; // 40-bit

KeyCredential session_credential =
    KeyCredential::session_key(3, session_key_bytes, "gateway-session");
const std::string command_text = "VALVE_ID=7;POSITION=75;CMD=OPEN";
Bytes command(command_text.begin(), command_text.end());

SealWireRequest req;
req.frame_class = FrameClass::ControlCommand;
req.identity = ctx;
req.level = SecurityLevel::EncMic128;
req.key = session_credential;
req.payload = ByteSpan(command); // 视图仅在本次 seal 调用期间有效

auto sealed = engine.seal_wire(req);   // Result<SealWireResult>
auto opened = engine.open_wire(sealed.value().frame);
if (!opened.ok()) {
    // opened.status().code: MicInvalid / KeyRoleViolation / ReplayDetected /
    // NonceReuse / CrossSubnetInjection / MicLengthDowngrade / ...
}
```

自定义帧格式的宿主可跳过 `wire_codec`，直接调用
`ccm_star_seal/ccm_star_open` 与 `build_nonce`，自行提供 AAD 与密钥。

## 密码学正确性

- AES-128 通过 FIPS-197 与 NIST SP 800-38A 已知答案向量。
- CCM* 通过 `tests/ccm_known_vectors.hpp` 中 9 组独立向量（由 Node/OpenSSL
  的 `aes-128-ccm` 生成，含 RFC 3610 向量 #1：
  密文 `604bb2fa70ecf7a447e6948bc310035b`、MIC-32 `869d3ce3`），
  覆盖 MIC-32/64/128、空载荷、单字节、跨块 AAD/载荷、仅认证等级。
  交付的测试编译期只依赖静态向量数据，不依赖 Node/OpenSSL。
- 全部测试在 `-Wall -Wextra -Wpedantic -Wshadow -Werror` 与
  `-fsanitize=address,undefined` 下通过。

## 非目标

- 不实现 802.15.4 物理层 / MAC 时序调度、ASN 时钟维护与真实空口收发；
  ASN/时间计数器由宿主协议栈提供。
- 不实现非对称入网（ISA100 允许的 ECDH 类 Join 流程）与密钥协商本身；
  引擎消费已分发的 Join/Master/Session 密钥并强制执行其角色边界。
- 参考帧封装是引擎自带的可测契约；与真实 IEC 62734 线路字节的对接由宿主
  用 `wire_codec` 的字段布局或底层 CCM API 完成。
