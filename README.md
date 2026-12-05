# TESLA 广播源认证引擎（C++17）

面向广域组播行情分发与卫星导航电文播发的可嵌入源认证引擎，按任务规定的
RFC 4082 风格 TESLA（Timed Efficient Stream Loss-Tolerant Authentication）
方案实现：单向密钥链、延迟密钥披露、接收端安全时钟验证、批量补验与抗 DoS
边界防护。**仅依赖 C++17 标准库**，内置 FIPS 180-4 SHA-256 与 RFC 2104
HMAC-SHA256，零第三方依赖，在 macOS Clang C++17 下编译与测试通过。

## 安全模型与算法

- **密钥链构造**：发送端生成末端随机种子 `K_N`，逆向迭代
  `K_j = F(K_{j+1}) = SHA256(0x00 || K_{j+1})`，直到初始承诺 `K_0`。
  接收端通过带外/认证通道获得 `K_0` 作为链锚点。
- **域分离**：每个区间用于 MAC 的密钥与链上密钥隔离：
  `K'_i = F'(K_i) = SHA256(0x01 || K_i)`，链上披露值不会直接成为认证密钥。
- **延迟披露**：区间 `i` 的数据包携带旧区间密钥 `K_{i-d}`；当 `i < d` 时
  密钥字段填全零并置 `FLAG_KEY_ZERO`。
- **当前区间标签**：`Tag = trunc_mac_len(HMAC-SHA256(K'_i, Prefix || Payload))`，
  其中 `Prefix` 是帧前 12 字节固定认证头（`i || seq || version || flags ||
  mac_len || reserved`）。
- **安全到达门（严格不等号）**：接收端在本地单调时刻 `t_r` 收到声称属于
  区间 `i` 的包时，首先计算
  `t_r + D_t < T_0 + (i + d) * T_int`（`D_t` 为时钟同步得到的上界偏差，
  满足 `t_s <= t_r + D_t`）。条件不成立（**包含边界恰好相等**）立即硬丢弃，
  不缓冲、不采信、不做任何链/MAC 信任操作。
- **跳步验证与批量补验**：对通过时间门的包，若携带的 `K_{i-d}` 领先于最新
  已验证锚点 `K_latest_verified`，在最多 `max_hash_steps` 次 `F` 迭代内核对
  `F^step(K_{i-d}) == K_latest_verified`；通过后更新锚点，并从新密钥逐跳
  反推 `K_m`、`K'_m`，回溯校验缓冲区中所有区间号 `<= i-d` 的待验报文，
  标签比较使用常量时间实现。
- **三类输出**：`Authenticated`（认证通过，含本次直接认证与 `bulk_authenticated`
  批量补验通过）、`Staged`（已安全暂存，等待密钥披露）、`Dropped`
  （`reason` 区分时间越界、重放、非法区间、容量、跳步超限、链不匹配、
  MAC 篡改、帧格式错误等）。

## 二进制帧格式（大端）

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 4 | 区间索引 `i`（uint32 BE） |
| 4 | 4 | 包序列号 `seq`（uint32 BE） |
| 8 | 1 | 帧版本（当前 `1`） |
| 9 | 1 | 标志位（bit0 = `FLAG_KEY_ZERO`：`K_{i-d}` 全零） |
| 10 | 1 | 截断 MAC 长度 `mac_len`（须等于引导参数） |
| 11 | 1 | 保留（0） |
| 12 | `mac_len` | 截断 HMAC-SHA256 标签 |
| 12+`mac_len` | 32 | 披露密钥 `K_{i-d}`（`i<d` 时全零） |
| 之后 | 可变 | 载荷 Payload |

MAC 覆盖精确的线上 12 字节前缀与载荷；标签与披露密钥追加在前缀之后，
披露密钥本身由密钥链真实性担保，不参与当前区间 MAC。

## 目录结构

- `include/tesla/sha256.hpp` — SHA-256 / HMAC-SHA256 / 常量时间比较 / hex 工具。
- `include/tesla/tesla.hpp` — 引导参数、帧编解码、`KeyChain`、`Sender`、
  `Receiver` 状态机与报告/统计类型。
- `src/sha256.cpp`、`src/tesla.cpp` — 实现。
- `tests/test_tesla.cpp` — 自包含单元测试（自带极简注册框架，无第三方依赖）。
- `examples/demo.cpp` — 发送-丢包-乱序-批量补验的可运行示例。
- `CMakeLists.txt` — 静态库 `tesla` + `tesla_tests`（CTest）+ `tesla_demo`。
- `build.sh` — macOS Clang / g++ 一键直接编译、运行测试与示例。

## 构建与测试

一键脚本（推荐，自动编译并运行全部测试与 demo）：

```bash
./build.sh
# 产物在 build-direct/tesla_tests 与 build-direct/tesla_demo
# 可用 BUILD_DIR=/path/to/dir CXX=clang++ ./build.sh 覆盖
```

CMake + CTest：

```bash
cmake -S . -B build -DCMAKE_CXX_COMPILER=clang++
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行 ./build/tesla_tests；示例为 ./build/tesla_demo
```

纯命令行（不依赖 CMake）：

```bash
clang++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Iinclude \
  src/sha256.cpp src/tesla.cpp tests/test_tesla.cpp -o tesla_tests
./tesla_tests
```

已在 Apple clang 21.0.0（arm64，MacOSX26.4 SDK）与 CMake 4.2.1 下验证：
严格 `C++17`（`CMAKE_CXX_EXTENSIONS OFF`）加 `-Wall -Wextra -Wpedantic -Werror`
零警告；11 个测试套件、272 项检查全部通过；
AddressSanitizer + UndefinedBehaviorSanitizer 下测试与示例均无诊断。
SHA-256/HMAC 已知答案向量与 Node.js/OpenSSL 独立实现逐字节一致。

> 本环境 `/usr/bin/ar`、`/usr/bin/git` 等是失效的 xcode-select shim
> （无活动开发者目录）。`CMakeLists.txt` 会通过
> `clang++ -print-prog-name=ar/ranlib` 自动改用 Command Line Tools 下的
> 真实归档器；`build.sh` 直接用编译器链接测试二进制，不经过 `ar`。

## 快速使用

```cpp
#include "tesla/tesla.hpp"
using namespace tesla;

// 1) 引导：确定性种子（生产环境用 KeyChain::buildRandom 或安全随机源）
Key seed = Sha256::hash(std::string("one-time-terminal-seed"));
KeyChain chain = KeyChain::build(/*N=*/16, seed);

Params params;
params.N = 16;            // 链长：节点 K_0..K_N，合法区间 0..N
params.T_int = 1000;      // 区间时长（调用方统一时间单位，如毫秒）
params.T_0 = 0;           // 区间 0 起始时刻
params.d = 2;             // 披露延迟（>=1 且 <=N）
params.mac_len = 10;      // 截断 MAC 长度（1..32）
params.K0 = chain.key(0); // 经带外认证通道分发的初始承诺

Sender sender(params, chain);
Receiver receiver(params); // 可用 ReceiverConfig 调整 D_t 与 DoS 上限

// 2) 发送端封帧（时间戳由协议栈在发送/接收侧分别注入）
ByteVector wire = sender.seal(/*i=*/0, /*seq=*/0, std::string("payload"));

// 3) 接收端在本地单调时刻 now 处理
ProcessReport report = receiver.process(wire, /*t_r=*/10);
if (report.verdict == PacketVerdict::Authenticated) {
    // 本包当场认证通过（区间 0 可直接用 K0 派生 K'_0）
} else if (report.verdict == PacketVerdict::Staged) {
    // 已安全暂存；report.bulk_authenticated / bulk_tampered 可能包含
    // 本次披露触发的历史缓冲包批量补验结果
} else {
    // report.reason 给出丢弃原因；安全时间门失败的包绝不入缓冲
}
```

时钟同步后可更新上界偏差：`receiver.setClockSkewBound(D_t);`。
`ReceiverStats` 提供各类计数，`Receiver::anchorIndex()/anchorKey()`
可观察链锚点推进。

## DoS 与边界防护

| 威胁/边界 | 防护 |
|---|---|
| 伪造超大 `i` 触发千万次哈希 | `i > N` 在时间门之后立即 `IntervalOutOfRange`；披露跳步 `j-L > max_hash_steps` 直接 `DisclosureJumpTooLarge`，不执行大循环；实际 `F` 迭代数恒 `<= max_hash_steps` |
| 单区间/总缓冲膨胀 | `max_packets_per_interval`、`max_pending_intervals`、`max_buffered_packets` 三重上限 |
| `(i,seq)` 重放 | 有界有序重放缓存（`max_replay_entries`），重复返回 `DuplicateReplay`，已认证包的 ID 也保留 |
| 负值/溢出时间算术 | 参数校验要求整条链边界 `T_0+(N+d)*T_int` 落在 int64 时间域；时间比较用无溢出的 uint64 checked 运算；`now<0` 等非法输入 fail-closed |
| 畸形帧 | 长度、版本、`mac_len` 一致性、`i<d` 零密钥标志/字段一致性全部校验 |
| MAC 伪造/篡改 | HMAC-SHA256 截断标签 + 常量时间核对；批量补验中失败包进入 `bulk_tampered` 并移除 |

## 测试覆盖（`tests/test_tesla.cpp`）

1. SHA-256/HMAC-SHA256 已知答案向量（空串、`abc`、百万 `a`、RFC 4231、
   狐狸 HMAC）、截断与常量时间比较、hex 编解码。
2. 引导参数校验（含负值、`d=0`、`d>N`、`mac_len` 越界、时间边界溢出）、
   接收配置与发送端 `K0`/链长不一致抛异常。
3. 域分离 `F`/`F'` 一致性：逐节点核对 `K_j=SHA256(0x00||K_{j+1})` 与
   `K'_i=SHA256(0x01||K_i)`，且两类输出互不相同。
4. 二进制帧大端布局、字段偏移、往返解码与畸形/版本/mac_len 拒绝。
5. 安全到达算术的严格不等号、`D_t` 平移、大区间与非法输入。
6. 越过披露边界（`now=边界` 精确相等、`now=边界+1`、`D_t` 平移后的相等点、
   `T_0` 偏移）时真实帧与伪造帧均被硬拦截，缓冲与锚点不变。
7. 标签/载荷篡改的即时 `MacMismatch` 与延迟披露后的批量 `bulk_tampered`
   检出；`(i,seq)` 重放拒绝（即时认证包与暂存包）。
8. 跨多区间丢包后的 4 跳链式跳步验证（`anchor_steps==4`）、批量补验，
   以及补验后迟到旧区间包利用派生缓存即时认证。
9. 超大跳步 DoS 阻断（声明万级跳步零大循环且耗时有界）、上限内伪密钥
   有界失败、`N+1` 与近 `UINT32_MAX` 区间拒绝、`max_hash_steps=1` 对真实
   大跳步的策略阻断。
10. 每区间/总包数/待验区间数三类容量上限。
11. 完整发送-丢包（区间 3、11、13）-乱序（i=6 先于 i=5）-后续披露
    （2 跳/1 跳混合）批量补验端到端流程，核对全部 13 条消息载荷与计数。

## 部署说明与限制

- 时间单位由集成方统一（建议毫秒），`T_0/T_int/D_t` 与每次 `now` 同量纲；
  引擎不读取系统时钟，`now` 应由协议栈的单调时钟注入，便于确定性测试。
- 索引约定：链含 `K_0..K_N` 共 `N+1` 个节点，合法包区间为 `0..N`。链尾
  最后 `d` 个区间的 `K_i` 不会被链内更晚区间的包披露；实际播发应让链长
  覆盖一个轮换周期，并在链耗尽前通过带外认证通道分发新的 `K_0`。
- 引擎对象按单接收线程设计；多线程收发时由外层加锁。
- 链与派生密钥缓存的内存上界为 `O(N)`（`N` 硬上限 `1,000,000`），
  缓冲与重放表均有严格容量上限，适合资源受限的嵌入环境。
