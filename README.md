# MIOTY / TS-UNB 安全帧组件（ETSI TS 103 357 风格）

纯 C++17 标准库实现的低功耗广域物联网（MIOTY，TS-UNB 电报拆分）基站/终端安全帧组件，
**零外部依赖**（不依赖 OpenSSL / mbedTLS / Boost）。内置 AES-128-ECB 分组原语、
AES-128-CMAC（32 位截断标签）与 AES-128-CTR 流加解密，完成子包重组认证、
EUI-64↔16 位短地址映射校验、乱序重组、重复/越界/超时拦截、会话状态机与 32 位防重放窗口。

## 需求与实现对照

| 任务要求 | 实现位置 | 测试 |
| --- | --- | --- |
| AES-128-ECB（FIPS-197，含解密） | `include/mioty/aes128.hpp`、`src/aes128.cpp` | `tests/test_aes.cpp`（FIPS-197 C.1、NIST SP 800-38A） |
| AES-128-CMAC + 32 位截断标签 | `include/mioty/cmac.hpp`、`src/cmac.cpp` | `tests/test_cmac.cpp`（RFC 4493 四组向量） |
| AES-128-CTR，计数器块绑定 EUI-64 / Packet Counter / 方向位 / 块序号 | `include/mioty/ctr.hpp`、`src/ctr.cpp` | `tests/test_ctr.cpp`（OpenSSL 独立对照向量、绑定差异、长度往返） |
| 帧类型/版本/方向/EUI-64/计数器/载荷长度纳入 CMAC | `src/frame.cpp`（CMAC 覆盖 19 字节规范头 + 密文） | `tests/test_frame.cpp`（篡改、保留位、版本、类型/方向一致性） |
| 分片索引/总数校验、乱序重组 | `include/mioty/fragment.hpp`、`include/mioty/reassembly.hpp` | `tests/test_reassembly.cpp`（含 64 分片逆序） |
| 拦截重复分片、越界分片号、超时半包拼接 | `src/reassembly.cpp` | 同上（重复/冲突/越界/超时重启/ purge） |
| EUI-64 与 16 位短地址映射 | `include/mioty/session.hpp` `AddressRegistry` | `tests/test_session.cpp`、`tests/test_e2e.cpp` |
| 会话状态机 UNATTACHED→ATTACH_REQUEST→ATTACHED→DETACHED | `SessionFsm`（`src/session.cpp`） | `tests/test_session.cpp`、`tests/test_e2e.cpp` |
| 32 位单调滑动窗防重放 | `ReplayWindow`（64 位位图，`src/replay_window.cpp`） | `tests/test_session.cpp` |
| 计数器触及 `0xFFFFFFFF` 强制拒收并触发重新附着、禁止密钥流回绕 | `COUNTER_EXHAUSTED` 哨兵、`CounterAllocator`、`SecureLink::dispatch`、`beginReattach` | `tests/test_overflow.cpp`（CTest 过滤 `overflow`） |
| CMAC 失效 / 保留位非零 / 跨方向反射原子回滚 | `SecureLink::receive` 先无状态验签，全部检查通过后才提交状态 | `tests/test_reflection.cpp`（CTest 过滤 `reflection`） |
| CMake 与测试 | `CMakeLists.txt`、`tests/` | `ctest`（7 个注册目标） |

## 目录结构

```
include/mioty/
  common.hpp          类型、错误码、大端序、常量时间比较、Result<T>
  aes128.hpp          AES-128（加密/解密，10 轮）
  cmac.hpp             RFC 4493 CMAC 与 32 位截断标签
  ctr.hpp              绑定字段的 CTR 计数器块与流加解密
  frame.hpp            线格式、帧密封/打开、头部规则
  fragment.hpp         子包描述符编解码与范围校验
  replay_window.hpp    64 位滑动窗 + 单调计数器分配器
  reassembly.hpp       (EUI-64, telegramId) 分组乱序重组/去重/超时
  session.hpp          会话 FSM、EUI↔短地址注册表、TerminalSession
  secure_link.hpp      高层门面：握手/收发/流水线/原子提交
  mioty.hpp            聚合头
  detail/aes_tables.hpp  由 GF(2⁸) 数学生成的 FIPS-197 S-box/逆 S-box
src/                   上述模块实现
tests/                 自研轻量注册式测试框架 + 49 个用例
examples/demo.cpp      端到端演示（握手→乱序重组→反射拦截→溢出重附）
```

## 线格式（大端）

安全帧 = 19 字节固定头 + 密文载荷 + 4 字节截断 CMAC：

| 偏移 | 长度 | 字段 |
| --- | --- | --- |
| 0 | 1 | 版本（当前 `0x01`） |
| 1 | 1 | 帧类型：`01` ATTACH_REQUEST / `02` ATTACH_ACCEPT / `03` ATTACH_REJECT / `04` UPLINK_DATA / `05` DOWNLINK_DATA / `06` DETACH |
| 2 | 1 | 标志：bit7=方向（1=下行，0=上行），bit6..0 为保留位，必须为 0 |
| 3 | 2 | 16 位短地址 |
| 5 | 8 | EUI-64 |
| 13 | 4 | 32 位 Packet Counter |
| 17 | 2 | 密文载荷长度（≤ 1024） |
| 19 | N | AES-128-CTR 密文 |
| 19+N | 4 | CMAC-128 的高 32 位截断标签 |

- **CMAC 输入**：规范头 19 字节（含版本、类型、标志/方向、短地址、EUI-64、计数器、
  载荷长度）紧跟密文；标签比较为常量时间。覆盖密文以保证载荷完整性。
- **CTR 计数器块（16 字节）**：`EUI-64[0..7] || PacketCounter(BE32)[8..11] ||
  方向位字节[12]（下行 `0x80`/上行 `0x00`）|| 块序号(BE24)[13..15]`。
  每个 16 字节块用 AES-128-ECB 加密计数器块后异或；块序号为显式字段，不存在整数回绕。
- **子包明文描述符**：`telegramId(BE16) || total(u8, 1..64) || index(u8, <total) ||
  dataLen(BE16) || data`。重组键为 `(EUI-64, telegramId)`，按 index 顺序拼接。

## 会话与防重放语义

- 每个终端（EUI-64）持有独立密钥、短地址映射、`SessionFsm`、接收滑动窗与发送计数器。
- 握手：终端 `buildAttachRequest()`（UNATTACHED/DETACHED→ATTACH_REQUEST）；
  基站收到后 `buildAttachAccept()`（→ATTACHED）；终端收到 ACCEPT 后进入 ATTACHED。
  `buildDetach()` / 基站收到 DETACH → DETACHED 并清空该终端半包。
- 接收窗为 64 位位图：新计数器推进窗口；窗口内乱序计数器只接受一次；重复返回
  `CounterReplay`，过旧返回 `CounterTooOld`；`0xFFFFFFFF` 返回 `CounterExhausted`。
- 发送计数器只增不回绕：最高可发 `0xFFFFFFFE`，触及 `0xFFFFFFFF` 即拒绝分配。
- 收到 `0xFFFFFFFF` 的帧（即便标签合法）：强制 `forceReattach()` → DETACHED 并置
  `reattachRequired`，丢弃该 EUI 的重组组，窗口不写入哨兵；随后 `beginReattach(eui, newKey)`
  轮换密钥并重置窗口/计数器/FSM。重附必须使用新密钥（或部署侧派生的新会话密钥），
  从根本上避免同一密钥下密钥流复用。
- **原子回滚流水线**：`SecureLink::receive` 先做纯解析与无状态 CMAC 验签/解密，
  再做方向（跨方向反射）、地址映射、FSM、滑动窗与分片校验；全部通过后才提交窗口、
  FSM 迁移与重组写入。因此 CMAC 失效、保留位非零、跨方向反射等拒绝路径不会改变任何会话状态。

## 构建与测试

需要 C++17 编译器与 CMake ≥ 3.16；无第三方依赖。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# 直接运行测试二进制，可按用例名子串过滤
./build/mioty_tests                 # 全部 49 个用例
./build/mioty_tests overflow         # 仅溢出/重附套件（4 例）
./build/mioty_tests reflection      # 仅跨方向反射/原子回滚套件（4 例）
./build/mioty_demo                  # 端到端演示
```

CTest 注册目标：`mioty_unit`、`mioty_crypto`、`mioty_reassembly`、`mioty_session`、
`mioty_overflow`、`mioty_reflection`、`mioty_e2e`。

macOS 沙箱中若 `/usr/bin/ar`、`/usr/bin/clang++` 是失效的 xcode-select 垫片，
`CMakeLists.txt` 会自动优先使用 `/Library/Developer/CommandLineTools/usr/bin` 下的
真实工具；Linux/其他环境不受影响。

## 快速使用

```cpp
#include "mioty/mioty.hpp"
using namespace mioty;

Eui64 eui = euiFromHex("02:00:00:00:00:00:00:01");
Bytes key = hexToBytes("000102030405060708090a0b0c0d0e0f");

LinkConfig bsCfg;
bsCfg.role = LinkRole::BaseStation;
bsCfg.terminals.push_back({eui, 0x1234, key});
SecureLink bs(bsCfg);

LinkConfig termCfg;
termCfg.role = LinkRole::Terminal;
termCfg.selfEui = eui; termCfg.selfShortAddress = 0x1234; termCfg.selfKey = key;
SecureLink term(termCfg);

auto req = term.buildAttachRequest();
bs.receive(req.value(), /*nowMs=*/1000);
auto acc = bs.buildAttachAccept(eui);
term.receive(acc.value(), 1000);

Fragment f{/*telegramId=*/0x1000, /*total=*/3, /*index=*/0, Bytes{'A','B','C'}};
auto frame = term.buildData(eui, f);
auto out = bs.receive(frame.value(), 1000);   // out.message 在末片到达时给出重组电报
```

更完整的上下行乱序、重复、反射与溢出流程见 `examples/demo.cpp` 与 `tests/test_*.cpp`。

## 验证说明

- AES-128 通过 FIPS-197 Appendix C.1 与 NIST SP 800-38A ECB 已知答案向量，加解密互逆。
- CMAC 通过 RFC 4493 全部四组向量（空 / 16 / 40 / 64 字节），32 位截断取 CMAC 高 4 字节。
- CTR 自定义计数器布局向量由 Node crypto（OpenSSL AES-128-ECB）独立生成并逐字节比对；
  另经 AddressSanitizer + UndefinedBehaviorSanitizer 全量测试通过。

## 范围与假设

本组件实现题目规定的安全帧与重组/会话机制，线格式为组件自定义的严谨二进制约定
（字段语义对齐 ETSI TS 103 357 / TS-UNB 的电报拆分、子包索引与上下行概念）；
实际部署中密钥由带外 provisioning 或附着过程的密钥协商/派生提供，重附时应轮换密钥。
时间戳由调用方以单调毫秒时钟注入，便于确定性测试与嵌入式移植。
